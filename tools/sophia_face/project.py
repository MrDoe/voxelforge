"""Her head shaped and coloured after the three reference pictures (used by
tools/blender_drystyle.py).

The cameras of the pictures and where her features lie come from fit.py
(fit.json), the skin and eye outlines from views.json. Warp bends the built head
onto those features; face_map() carries the pictures' skin onto it, each picture
where it sees the surface best, so from its camera the face matches it pixel for
pixel.
"""
import json
import os

import numpy as np

import fit

try:  # only inside Blender; the fitting above runs without it
    from mathutils import Vector
    from mathutils.bvhtree import BVHTree
except ImportError:
    Vector = BVHTree = None

HERE = os.path.dirname(os.path.abspath(__file__))
FIT = json.load(open(os.path.join(HERE, "fit.json")))
VIEWS = json.load(open(os.path.join(HERE, "views.json")))
# spots that stay where the built head has them
STILL = [(-0.012, 0.0, 0.843), (-0.112, 0.0, 0.700), (-0.090, 0.0, 0.790), (-0.100, 0.0, 0.625),
         (-0.030, 0.076, 0.775), (-0.030, -0.076, 0.775),
         (-0.075, 0.068, 0.685), (-0.075, -0.068, 0.685), (-0.048, 0.055, 0.575), (-0.048, -0.055, 0.575),
         (0.005, 0.0, 0.565)]


class Warp:
    """A smooth bending of space that takes each model feature to where the
    pictures put it and leaves the STILL spots; fit_outline() bends on until
    outline and profile match. Gaussian bumps of size REACH at those spots,
    weighted for the least bending that does it (kernel ridge)."""

    REACH = 0.032        # model units
    STIFF = 0.4          # how much the least bending counts
    EVEN = 0.0015        # how nearly her two sides stay alike
    FEATURE, ANCHOR, EDGE, DEPTH = 0.0012, 0.004, 0.0009, 0.0030  # how closely each is held

    def __init__(self):
        names = sorted(FIT["points"])
        self.features = np.array([FIT["model"][n] for n in names])
        self.moves = np.array([FIT["points"][n] for n in names]) - self.features
        self.at = np.vstack([self.features, np.array(STILL)])
        path = os.path.join(HERE, "stereo.json")  # depths the pictures agree on
        self.depths = json.load(open(path)) if os.path.exists(path) else []
        self.pairs = np.zeros((0, 3))  # spots of her left side, kept like their mirrors
        self._solve([])

    def _bumps(self, p, at=None):
        at = self.at if at is None else at
        d2 = ((p[:, None] - at[None]) ** 2).sum(2)
        return np.exp(-d2 / self.REACH ** 2)

    def _solve(self, edges):
        """edges: (spot on the head, direction, how far it has to go that way)."""
        n = len(self.at)
        K = self._bumps(self.at)
        A = np.zeros((3 * n, 3 * n))
        b = np.zeros(3 * n)
        for axis in range(3):
            A[axis * n: (axis + 1) * n, axis * n: (axis + 1) * n] = self.STIFF * K + 1e-9 * np.eye(n)

        def held(pts, to, how):
            P = self._bumps(pts)
            for axis in range(3):
                s = slice(axis * n, (axis + 1) * n)
                A[s, s] += P.T @ P / how ** 2 * 1e-4
                b[s] += P.T @ to[:, axis] / how ** 2 * 1e-4

        nf = len(self.features)
        held(self.features, self.moves, self.FEATURE)
        held(np.array(STILL), np.zeros((len(STILL), 3)), self.ANCHOR)
        if len(self.pairs):
            P, Q = self._bumps(self.pairs), self._bumps(self.pairs * (1.0, -1.0, 1.0))
            for axis, sign in enumerate((1.0, -1.0, 1.0)):
                G = P - sign * Q
                s = slice(axis * n, (axis + 1) * n)
                A[s, s] += G.T @ G / self.EVEN ** 2 * 1e-4 * 0.3
        if edges:
            pts = np.array([e[0] for e in edges])
            P = self._bumps(pts)
            G = np.zeros((len(edges), 3 * n))
            for k, (_, along, _) in enumerate(edges):
                for axis in range(3):
                    G[k, axis * n: (axis + 1) * n] = P[k] * along[axis]
            to = np.array([e[2] for e in edges])
            A += G.T @ G / self.EDGE ** 2 * 1e-4
            b += G.T @ to / self.EDGE ** 2 * 1e-4
        if self.depths:
            P = self._bumps(np.array([d["at"] for d in self.depths]))
            along = np.array([d["along"] for d in self.depths])
            G = np.concatenate([P * along[:, axis: axis + 1] for axis in range(3)], 1)
            weight = np.array([d["score"] for d in self.depths]) ** 2 / self.DEPTH ** 2 * 1e-4
            to = np.array([d["to"] for d in self.depths])
            A += (G * weight[:, None]).T @ G
            b += (G * weight[:, None]).T @ to
        self.w = np.linalg.solve(A, b).reshape(3, n).T

    def fit_outline(self, head, turns=24):
        """Bend on until her head (points `head`, unbent) reaches the outline and
        profile as every picture has them."""
        spots = [(name, u, v, edge) for name in ("front", "left", "right") for u, v, edge in VIEWS[name]["outline"]]
        cams = {name: (FIT["cameras"][name], fit.camera(FIT["cameras"][name])) for name in ("front", "left", "right")}
        side = head[(head[:, 1] > 0.006) & (head[:, 2] > 0.60) & (head[:, 2] < 0.79) & (head[:, 0] > 0.02)]
        self.pairs = side[:: max(1, len(side) // 700)]
        # bumps along the edges too, chosen where the edges are now
        bent = self(head)
        seen = {name: fit.project(c, bent) for name, (c, _) in cams.items()}
        more = [head[self._edge(seen[name], u, v, edge)[0]] for name, u, v, edge in spots]
        self.at = np.vstack([self.at, np.array(more)])
        if self.depths:  # bumps among the measured spots too
            for d in self.depths:
                if np.linalg.norm(self.at - d["at"], axis=1).min() > 0.012:
                    self.at = np.vstack([self.at, d["at"]])
        self._solve([])
        for turn in range(turns):
            bent = self(head)
            seen = {name: fit.project(c, bent) for name, (c, _) in cams.items()}
            edges, off = [], []
            for name, u, v, edge in spots:
                k, now = self._edge(seen[name], u, v, edge)
                pos, right, up, ahead, f = cams[name][1]
                miss = (v if edge == "B" else u) - now
                along = -up if edge == "B" else right
                step = float(np.clip(miss * ((bent[k] - pos) @ ahead) / f, -0.006, 0.006))
                edges.append((head[k], along, float((bent[k] - head[k]) @ along) + step))
                off.append(miss)
            if turn in (0, turns - 1):
                for name in ("front", "left", "right"):
                    mine = [abs(m) for m, sp in zip(off, spots) if sp[0] == name]
                    print("outline %-5s turn %d: mean %.1f px, worst %.0f" % (name, turn, np.mean(mine), max(mine)))
            self._solve(edges)

    @staticmethod
    def _edge(at, u, v, edge):
        """Which point makes the edge at this spot of the picture, and where."""
        axis, across, value = (1, 0, u) if edge == "B" else (0, 1, v)
        near = np.nonzero(np.abs(at[:, across] - value) < 2.5)[0]
        k = near[np.argmin(at[near, axis]) if edge == "L" else np.argmax(at[near, axis])]
        return k, at[k, axis]

    def __call__(self, p):
        """The points p (n x 3), bent."""
        out = np.array(p, float)
        for a in range(0, len(out), 40000):
            part = out[a: a + 40000]
            fade = np.clip((part[:, 2] - 0.555) / 0.030, 0.0, 1.0)[:, None]
            out[a: a + 40000] = part + (self._bumps(part) @ self.w) * fade
        return out


def inside(poly, x, y):
    """Which of the points lie in the polygon (even-odd)."""
    hit = np.zeros(x.shape, bool)
    for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
        if y0 == y1:
            continue
        cross = ((y0 > y) != (y1 > y)) & (x < x0 + (y - y0) * (x1 - x0) / (y1 - y0))
        hit ^= cross
    return hit


def soft_mask(poly, grow=5):
    """The polygon as a picture of 0..1, fading inwards over `grow` pixels."""
    y, x = np.mgrid[0:fit.H, 0:fit.W].astype(float) + 0.5
    m = inside(poly, x, y).astype(float)
    for axis in (0, 1):
        for _ in range(2):
            m = sum(np.roll(m, k, axis) for k in range(-grow, grow + 1)) / (2 * grow + 1)
    return np.clip((m - 0.5) * 2.0, 0.0, 1.0)


def sample(img, at):
    """Bilinear: img (rows from the top) at pixel positions n x 2."""
    x = np.clip(at[:, 0] - 0.5, 0, img.shape[1] - 1.001)
    y = np.clip(at[:, 1] - 0.5, 0, img.shape[0] - 1.001)
    i, j = y.astype(int), x.astype(int)
    di, dj = y - i, x - j
    if img.ndim == 3:
        di, dj = di[:, None], dj[:, None]
    return ((img[i, j] * (1 - dj) + img[i, j + 1] * dj) * (1 - di)
            + (img[i + 1, j] * (1 - dj) + img[i + 1, j + 1] * dj) * di)


def soften(m, grow=5):
    """A 0/1 mask fading inwards over `grow` pixels."""
    for axis in (0, 1):
        for _ in range(2):
            m = sum(np.roll(m, k, axis) for k in range(-grow, grow + 1)) / (2 * grow + 1)
    return np.clip((m - 0.5) * 2.0, 0.0, 1.0)


class Pictures:
    """The reference pictures. `short` (her hair short, the whole neck and her
    shoulders in sight) colours neck and shoulders; the others her head."""

    NECK = (0.600, 0.575)  # from here down the short-hair picture takes over
    # the studio pictures (672 x 950, in the middle of the 864 x 1152 frame): her
    # neck, chest, shoulders and tank top; where they exist they replace `short`
    BODY = ("sfront", "sleft", "sright")

    def __init__(self, folder, load):
        """`load(path)` gives an image as rows-from-the-top floats, h x w x 3."""
        self.views = []
        # VF_STUDIO_FACE: the studio pictures colour her face too (the head is bent
        # onto their landmarks, studio_warp.py); the first photos are left out
        self.studio = bool(os.environ.get("VF_STUDIO_FACE"))
        names = self.BODY if self.studio else ("front", "left", "right", "short") + self.BODY
        for name in names:
            path = os.path.join(folder, name + ".jpg")
            if self.studio and name == "sfront" and os.path.exists(os.path.join(folder, "sfront3.jpg")):
                path = os.path.join(folder, "sfront3.jpg")  # the same camera, softer light
            if name not in FIT["cameras"] or name not in VIEWS or not os.path.exists(path):
                continue
            cam = FIT["cameras"][name]
            view = VIEWS[name]
            if "mask" in view:
                mask = soften((load(os.path.join(HERE, view["mask"]))[..., 0] > 0.5).astype(float), 3)
            else:
                mask = soft_mask(view["skin"])
            head = os.path.join(HERE, name + "_headmask.png")
            if self.studio and os.path.exists(head):  # her face as well as her body
                mask = np.maximum(mask, soften((load(head)[..., 0] > 0.5).astype(float), 3))
            self.views.append((name, cam, load(path), mask, fit.camera(cam)[0]))
        if any(v[0] in self.BODY for v in self.views):
            self.views = [v for v in self.views if v[0] != "short"]

    def colour(self, pos, nrm, tree, gains=None):
        """Per point: its colour, how well it was seen (0 = not at all)."""
        n = len(pos)
        total, weight = np.zeros((n, 3)), np.zeros(n)
        seen = {}
        for name, cam, img, mask, eye in self.views:
            at = fit.project(cam, pos)
            to = eye - pos
            to /= np.linalg.norm(to, axis=1)[:, None]
            facing = np.clip(((nrm * to).sum(1) - 0.15) / 0.85, 0.0, 1.0)
            w = sample(mask, at) * facing ** 4
            if name == ("sfront" if self.studio else "front"):  # the middle of her face only it sees squarely
                w *= 1.0 + 8.0 * np.clip((0.030 - np.abs(pos[:, 1])) / 0.015, 0.0, 1.0)
            low = np.clip((self.NECK[0] - pos[:, 2]) / (self.NECK[0] - self.NECK[1]), 0.0, 1.0)
            if self.studio:
                w *= 1.0 + 5.0 * low
                if name != "sfront":  # the profiles see the middle of her face too flatly: ghosts of brows and lids
                    w *= np.clip((np.abs(pos[:, 1]) - 0.045) / 0.030, 0.0, 1.0) * (pos[:, 2] < 0.80) + (pos[:, 0] < -0.01)
            else:
                w *= 6.0 * low if name == "short" or name in self.BODY else 1.0 - 0.9 * low
            for k in np.nonzero(w > 1e-4)[0]:  # hidden behind the nose or cheek?
                if tree.ray_cast(Vector(pos[k] + nrm[k] * 0.004), Vector(to[k]), 0.4)[0] is not None:
                    w[k] = 0.0
            if name == os.environ.get("VF_FACE_SKIP"):  # measuring the shape against it
                w = w * 0.0
            seen[name] = (sample(img, at), w)
        out = {}
        ref = "sfront" if self.studio else "front"
        front, wf = seen[ref]
        for name, (c, w) in seen.items():
            both = (w > 0.05) & (wf > 0.05)
            gain = np.ones(3)
            if gains is not None:
                gain = gains.get(name, gain)
            elif name != ref and both.sum() > 500:  # the light differs a little
                gain = np.clip(np.median(front[both], 0) / np.maximum(np.median(c[both], 0), 0.02), 0.92, 1.10)
            out[name] = gain
            total += c * gain * w[:, None]
            weight += w
        self.last = {name: (c * out[name], w) for name, (c, w) in seen.items()}  # per picture, for blend()
        return total / np.maximum(weight, 1e-9)[:, None], weight, out

    def blend(self, shape, radius=10):
        """The last colour() call's pictures blended on a map of `shape` (rows,
        cols): coarse light with wide, soft weights, fine detail with the sharp
        ones - no seam where one picture hands over to the next (their light
        differs more than a gain can make up)."""
        def soft(a):
            for axis in (0, 1):
                c = np.cumsum(np.pad(a, [(radius + 1, radius) if k == axis else (0, 0) for k in range(a.ndim)], mode="edge"), axis)
                a = (np.take(c, range(2 * radius + 1, c.shape[axis]), axis) - np.take(c, range(0, c.shape[axis] - 2 * radius - 1), axis)) / (2 * radius + 1)
            return a
        lo_c, lo_w, hi_c, hi_w = 0.0, 0.0, 0.0, 0.0
        for c, w in self.last.values():
            c, w = c.reshape(*shape, 3), w.reshape(shape)
            ws = soft(w)
            low = soft(c * w[..., None]) / np.maximum(ws, 1e-6)[..., None]  # each picture's own coarse light
            lo_c = lo_c + low * ws[..., None]
            lo_w = lo_w + ws
            hi_c = hi_c + (c - low) * w[..., None]
            hi_w = hi_w + w
        return lo_c / np.maximum(lo_w, 1e-9)[..., None] + hi_c / np.maximum(hi_w, 1e-9)[..., None]


def shows_skin(p):
    """Does the picture that sees this spot of her head best show skin there?"""
    x, y = p[0], abs(p[1])
    name = "front" if np.arctan2(y, x + 0.010) < 0.55 else ("left" if p[1] > 0 else "right")
    at = fit.project(FIT["cameras"][name], np.array([p]))
    return bool(inside([tuple(q) for q in VIEWS[name]["skin"]], at[:, 0], at[:, 1])[0])


def tree_of(verts, faces):
    return BVHTree.FromPolygons([Vector(v) for v in verts], faces)


def fill(img, have, tone):
    """What is missing, from ever coarser copies of what is there."""
    if min(img.shape[:2]) <= 4:
        return np.where(have[..., None], img, tone)
    h, w = img.shape[0] // 2 * 2, img.shape[1] // 2 * 2
    part = (img * have[..., None])[:h, :w].reshape(h // 2, 2, w // 2, 2, 3).sum((1, 3))
    n = have[:h, :w].reshape(h // 2, 2, w // 2, 2).sum((1, 3))
    coarse = fill(part / np.maximum(n, 1)[..., None], n > 0, tone)
    up = coarse.repeat(2, 0).repeat(2, 1)
    up = np.pad(up, ((0, img.shape[0] - up.shape[0]), (0, img.shape[1] - up.shape[1]), (0, 0)), mode="edge")
    for axis in (0, 1):
        up = (up * 2 + np.roll(up, 1, axis) + np.roll(up, -1, axis)) / 4
    return np.where(have[..., None], img, up)
