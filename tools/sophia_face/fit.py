#!/usr/bin/env python3
"""Cameras of the three reference pictures, and where her features lie in space:
fit both together (a small bundle adjustment).

    python3 tools/sophia_face/fit.py [out.json]

MODEL: points read off straight front and side renders of the bare head (model
units). PHOTOS: the same points read off the pictures (pixels of 864 x 1152).
The result says, per picture, the camera, and for every point where it should
lie; the difference to MODEL is how her face has to be reshaped.
"""
import json
import sys

import numpy as np

W, H = 864, 1152

MODEL = {  # x ahead, y to her left, z up
    "iris_l": (0.0925, 0.0325, 0.7075), "iris_r": (0.0925, -0.0345, 0.7075),
    "eyein_l": (0.092, 0.021, 0.705), "eyein_r": (0.092, -0.021, 0.705),
    "eyeout_l": (0.079, 0.049, 0.708), "eyeout_r": (0.079, -0.047, 0.708),
    "brow_l": (0.082, 0.054, 0.727), "brow_r": (0.082, -0.053, 0.725),
    "nose": (0.134, -0.001, 0.668), "subnas": (0.119, -0.001, 0.656),
    "ulip": (0.120, -0.002, 0.641), "llip": (0.115, -0.002, 0.627),
    "mouth_l": (0.104, 0.026, 0.633), "mouth_r": (0.104, -0.030, 0.633),
    "chin": (0.104, -0.001, 0.606), "chinb": (0.090, -0.001, 0.593),
    "eartop_l": (-0.030, 0.088, 0.727), "eartop_r": (-0.030, -0.088, 0.727),
    "lobe_l": (-0.015, 0.084, 0.669), "lobe_r": (-0.015, -0.084, 0.669),
    "tragus_l": (-0.009, 0.083, 0.695), "tragus_r": (-0.009, -0.083, 0.695),
    "earback_l": (-0.037, 0.092, 0.701), "earback_r": (-0.037, -0.092, 0.701),
}
PHOTOS = {
    "front": {"iris_l": (502, 537), "iris_r": (373, 536), "eyeout_r": (339, 537), "eyein_r": (398, 540),
              "eyein_l": (472, 541), "eyeout_l": (530, 538), "brow_r": (325, 516), "brow_l": (548, 515),
              "nose": (433, 607), "subnas": (432, 625), "mouth_r": (381, 664), "mouth_l": (484, 665),
              "ulip": (430, 658), "llip": (430, 687), "chinb": (434, 738), "eartop_l": (583, 517),
              "lobe_l": (561, 606), "earback_l": (585, 540)},
    "left": {"iris_l": (242, 467), "iris_r": (141, 472), "eyein_l": (214, 462), "eyeout_l": (299, 474),
             "brow_l": (331, 430), "nose": (99, 569), "subnas": (150, 609), "mouth_l": (236, 676),
             "ulip": (136, 651), "llip": (149, 700), "chin": (164, 766), "chinb": (214, 798),
             "eartop_l": (562, 457), "lobe_l": (509, 622), "tragus_l": (501, 569), "earback_l": (599, 519)},
    "right": {"iris_r": (595, 470), "iris_l": (699, 474), "eyeout_r": (550, 475), "eyein_r": (624, 468),
              "brow_r": (502, 439), "nose": (745, 575), "subnas": (700, 603), "mouth_r": (606, 678),
              "ulip": (706, 653), "llip": (692, 705), "chin": (680, 766), "chinb": (631, 799),
              "eartop_r": (266, 454), "lobe_r": (327, 622), "tragus_r": (341, 566), "earback_r": (238, 500)},
}
START_AZ = {"front": 0.0, "left": 1.0, "right": -1.0}  # radians towards her left
# how far a point may move from the model before it costs as much as 3 px
SLACK = {n: (0.012 if n.startswith(("ear", "lobe", "tragus")) else 0.004) for n in MODEL}


def camera(c):
    """(position, right, up, forward, focal) of the parameters c."""
    az, el, roll, dist, tx, ty, tz, f = c
    back = np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), np.sin(el)])
    pos = np.array([tx, ty, tz]) + dist * back
    fwd = -back
    right = np.cross(fwd, (0.0, 0.0, 1.0))
    right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    cr, sr = np.cos(roll), np.sin(roll)
    return pos, right * cr + up * sr, up * cr - right * sr, fwd, f


def project(c, p):
    """Pixels of the points p (n x 3) through camera c."""
    pos, right, up, fwd, f = camera(c)
    d = p - pos
    z = d @ fwd
    return np.stack([W / 2 + f * (d @ right) / z, H / 2 - f * (d @ up) / z], 1)


def solve():
    names = sorted(MODEL)
    index = {n: i for i, n in enumerate(names)}
    model = np.array([MODEL[n] for n in names])
    views = sorted(PHOTOS)
    cams = np.array([[START_AZ[v], 0.0, 0.0, 1.2, 0.04, 0.0, 0.67, 2200.0] for v in views])
    nc, npt = cams.size, model.size

    def residuals(x):
        cs, pts = x[:nc].reshape(-1, 8), x[nc:].reshape(-1, 3)
        r = []
        for c, v in zip(cs, views):
            seen = PHOTOS[v]
            at = project(c, pts[[index[n] for n in seen]])
            r.extend(((at - np.array(list(seen.values()))) / 3.0).ravel())
            r.append((c[7] - 2400.0) / 500.0)   # a portrait lens
            r.append(c[1] / 0.20)               # held about level
            r.append(c[2] / 0.10)
        r.extend(((pts - model) / np.array([SLACK[n] for n in names])[:, None]).ravel())
        # her face is nearly the same on both sides
        for n in names:
            if n.endswith("_l"):
                a, b = pts[index[n]], pts[index[n[:-2] + "_r"]]
                r.extend((a * (1, 1, 1) - b * (1, -1, 1)) / 0.004)
        return np.array(r)

    x = np.concatenate([cams.ravel(), model.ravel()])
    lam = 1e-2
    for _ in range(80):
        r = residuals(x)
        J = np.empty((r.size, x.size))
        for k in range(x.size):
            h = 1e-5 if k >= nc or k % 8 < 7 else 1e-2
            y = x.copy()
            y[k] += h
            J[:, k] = (residuals(y) - r) / h
        A = J.T @ J
        step = np.linalg.solve(A + lam * np.diag(np.diag(A) + 1e-9), -J.T @ r)
        if np.sum(residuals(x + step) ** 2) < np.sum(r ** 2):
            x, lam = x + step, lam * 0.4
        else:
            lam *= 6.0
    cs, pts = x[:nc].reshape(-1, 8), x[nc:].reshape(-1, 3)
    return views, cs, names, pts, model


def main():
    views, cs, names, pts, model = solve()
    out = {"cameras": {}, "points": {n: [round(float(v), 5) for v in p] for n, p in zip(names, pts)},
           "model": {n: list(MODEL[n]) for n in names}}
    for v, c in zip(views, cs):
        out["cameras"][v] = [float(k) for k in c]
        seen = PHOTOS[v]
        err = np.linalg.norm(project(c, pts[[names.index(n) for n in seen]]) - np.array(list(seen.values())), axis=1)
        worst = sorted(zip(err, seen), reverse=True)[:3]
        print("%-5s az %5.1f el %5.1f roll %4.1f dist %.3f f %4.0f | error mean %.1f px, worst %s" % (
            v, *np.degrees(c[:3]), c[3], c[7], err.mean(), ", ".join("%s %.0f" % (n, e) for e, n in worst)))
    move = np.linalg.norm(pts - model, axis=1) * 1000
    print("points move: mean %.1f mm, most %s" % (
        move.mean(), ", ".join("%s %.0f" % (names[i], move[i]) for i in np.argsort(-move)[:5])))
    if len(sys.argv) > 1:
        json.dump(out, open(sys.argv[1], "w"), indent=1)


if __name__ == "__main__":
    main()
