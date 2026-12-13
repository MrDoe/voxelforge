#!/usr/bin/env python3
"""Depth of her face from the pictures themselves (stereo).

    python3 tools/sophia_face/stereo.py HEAD.npy PHOTOS [out.json]

Outline and profile fix only the rim; cheeks, brows, eyes and lips could still
lie too deep or too high. For spots on the bent head, the same patch of skin is
compared between the front picture and a side one while the spot slides along
the front camera's ray; where the two patches agree best is where it lies.
HEAD.npy: the unbent head, rings x 512 points (VF_DUMP_HEAD).
The result feeds Warp (stereo.json).
"""
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fit
import project

SIDE = np.linspace(-0.0045, 0.0045, 17)    # the patch's extent on the skin
DEPTH = np.arange(-0.010, 0.01001, 0.0005)  # how far a spot may slide


def high(path):
    """The picture in grey with its lighting taken out."""
    a = np.asarray(Image.open(path).convert("L"), float)
    k = 8
    c = np.cumsum(np.cumsum(np.pad(a, ((k + 1, k), (k + 1, k)), mode="edge"), 0), 1)
    n = 2 * k + 1
    return a - (c[n:, n:] - c[:-n, n:] - c[n:, :-n] + c[:-n, :-n]) / n ** 2


def measure(head, photos, warp):
    full = head.reshape(-1, 512, 3)
    bent = warp(head).reshape(full.shape)
    along = np.roll(bent, -1, 1) - np.roll(bent, 1, 1)
    down = np.gradient(bent, axis=0)
    nrm = np.cross(down, along)
    nrm /= np.maximum(np.linalg.norm(nrm, axis=2), 1e-12)[..., None]
    outward = bent - np.array([-0.010, 0.0, 0.70])
    nrm *= np.sign((nrm * outward).sum(2) + 1e-12)[..., None]
    pick = (slice(6, -6, 7), slice(0, 512, 5))
    pts, unbent, normals = bent[pick].reshape(-1, 3), full[pick].reshape(-1, 3), nrm[pick].reshape(-1, 3)
    cams = {n: fit.camera(project.FIT["cameras"][n]) for n in ("front", "left", "right")}
    img = {n: high(os.path.join(photos, n + ".jpg")) for n in cams}
    mask = {n: project.soft_mask(project.VIEWS[n]["skin"], 8) for n in cams}
    front_pos = cams["front"][0]
    found = []
    for p, h, nm in zip(pts, unbent, normals):
        if not (p[0] > 0.01 and 0.596 < p[2] < 0.785):
            continue
        if p[2] > 0.695 and abs(p[1]) > 0.046:
            continue  # her temples: hair reaches into the side pictures there
        side = "left" if p[1] > 0 else "right"
        ok = True
        for name in ("front", side):
            to = cams[name][0] - p
            at = fit.project(project.FIT["cameras"][name], p[None])
            ok &= float(nm @ to / np.linalg.norm(to)) > 0.5 and project.sample(mask[name], at)[0] > 0.9
            # not by the outline: there the patch reaches round the rim
            spots = np.array([(u, v) for u, v, _ in project.VIEWS[name]["outline"]])
            ok &= float(np.linalg.norm(spots - at[0], axis=1).min()) > 28
        if not ok:
            continue
        ray = p - front_pos
        ray /= np.linalg.norm(ray)
        e1 = np.cross(nm, (0.0, 0.0, 1.0))
        e1 /= np.linalg.norm(e1)
        e2 = np.cross(nm, e1)
        patch = (e1[None, None] * SIDE[None, :, None] + e2[None, None] * SIDE[:, None, None]).reshape(-1, 3)
        score = np.zeros(len(DEPTH))
        for k, t in enumerate(DEPTH):
            q = p + ray * t + patch
            a, b = (project.sample(img[n], fit.project(project.FIT["cameras"][n], q)) for n in ("front", side))
            a, b = a - a.mean(), b - b.mean()
            score[k] = (a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-9)
        k = int(np.argmax(score))
        if score[k] < 0.45 or k in (0, len(DEPTH) - 1) or score[k] - np.median(score) < 0.25:
            continue  # nothing there to tell one depth from another
        fine = 0.5 * (score[k - 1] - score[k + 1]) / (score[k - 1] - 2 * score[k] + score[k + 1] - 1e-9)
        t = DEPTH[k] + fine * 0.0005
        found.append({"at": h.tolist(), "along": ray.tolist(), "to": float((p - h) @ ray + t),
                      "off": float(t), "score": float(score[k])})
    return found


def agreed(found, warp):
    """Skin is smooth: a spot takes mostly what its neighbours say."""
    at = warp(np.array([f["at"] for f in found]))
    off = np.array([f["off"] for f in found])
    out = []
    for i, f in enumerate(found):
        d = np.linalg.norm(at - at[i], axis=1)
        near = (d < 0.016) & (d > 0)
        if near.sum() < 3:
            continue  # alone: nobody to tell whether it is right
        mid = float(np.median(off[near]))
        new = 0.5 * off[i] + 0.5 * mid if abs(off[i] - mid) < 0.0025 else mid
        out.append(dict(f, off=float(new), to=f["to"] + float(new - off[i])))
    return out


def main():
    head, photos = np.load(sys.argv[1]), sys.argv[2]
    out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(project.HERE, "stereo.json")
    front = head[head[:, 0] > -0.010]
    if os.path.exists(out):
        os.replace(out, out + ".before")  # start from outline and profile alone
    for turn in range(6):
        warp = project.Warp()
        warp.fit_outline(front)
        found = agreed(measure(head, photos, warp), warp)
        off = np.array([abs(f["off"]) for f in found]) * 1000
        print("stereo turn %d: %d spots, off by median %.1f mm, 90%% %.1f mm" % (
            turn, len(found), np.median(off), np.percentile(off, 90)))
        if turn < 5:
            json.dump(found, open(out, "w"))


if __name__ == "__main__":
    main()
