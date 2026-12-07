#!/usr/bin/env python3
"""LighthouseIsle's coral reef south of the island, its sea grass and the fish.

    python3 tools/isle_reef.py [reef|fish|world] ...      (default: all)

  reef   micro/isle_reef_N.vxw (rock heads with their corals, sponges, anemones, urchins,
         stars and clams), micro/isle_seagrass_N.vxw (meadows of blades)
  fish   micro/isle_fish_*.vxw, isle_turtle.vxw, isle_ray.vxw: each its own file (a layer is
         told apart by its file), facing +Z, moving by `swim R SPEED START BOB`
  world  inserts the layers into world.json (positions from the heightmap, so every reef
         head sits in the sea bed and every fish swims in the water above its own reef)

Objects are written by build/vf_microvox through tools/isle_micro.Cells. The manifest is
changed by inserting entries only: its other lines stay byte for byte (the app and vf_mcp
rewrite it whole, which loses the hand-kept parts, so they are not used here).
"""
import json
import math
import os
import random
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from isle_micro import Cells, PLAIN, ROOT, mirrored  # noqa: E402

SCENERY = os.path.join(ROOT, "scenery", "LighthouseIsle")
WATER = -0.9          # the sea's surface (game.json player.waterLevel)
HM_WORLD, HM_MIN, HM_MAX = 102.4, -8.0, 24.0

ROCK = [(88, 84, 82), (104, 98, 92), (78, 80, 76)]
ALGAE = [(70, 98, 62), (86, 112, 70), (62, 88, 74)]
CORALS = {                                  # a colony's base colour and its lighter tips
    "pink": ((220, 104, 138), (250, 170, 196)),
    "lilac": ((156, 108, 196), (212, 176, 240)),
    "orange": ((232, 140, 62), (252, 196, 120)),
    "yellow": ((226, 196, 74), (250, 236, 150)),
    "teal": ((58, 176, 160), (150, 236, 220)),
    "green": ((110, 170, 78), (190, 230, 130)),
    "red": ((196, 54, 58), (240, 120, 110)),
    "blue": ((78, 124, 208), (160, 196, 250)),
}


# ---------------------------------------------------------------- seabed --
_hm = None


def seabed(x, z):
    """The sea bed's height (m) at a place, from the isle's heightmap."""
    global _hm
    if _hm is None:
        from PIL import Image
        im = Image.open(os.path.join(SCENERY, "heightmap.png"))
        _hm = (im.load(), im.size[0])
    px, n = _hm
    u = min(n - 1, max(0, int((x / HM_WORLD + 0.5) * (n - 1) + 0.5)))
    v = min(n - 1, max(0, int((z / HM_WORLD + 0.5) * (n - 1) + 0.5)))
    return HM_MIN + px[u, v] / 65535.0 * (HM_MAX - HM_MIN)


# ------------------------------------------------------------- the pieces --
def tint(rgb, k):
    return tuple(max(0, min(255, int(c * k))) for c in rgb)


def mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def paint(c, lo, hi, inside, colour, mat=PLAIN, jitter=5, seed=0):
    """Like Cells.fill, but `colour(p)` picks each cell's colour (None = skip the cell)."""
    v = c.voxel
    for i in range(math.floor(lo[0] / v), math.ceil(hi[0] / v)):
        for j in range(math.floor(lo[1] / v), math.ceil(hi[1] / v)):
            for k in range(math.floor(lo[2] / v), math.ceil(hi[2] / v)):
                p = ((i + 0.5) * v, (j + 0.5) * v, (k + 0.5) * v)
                if inside(p):
                    col = colour(p)
                    if col is not None:
                        c.put(i, j, k, mat, col, jitter, seed)


def lump(p, f, a=1.0):
    return a * math.sin(p[0] * f) * math.sin(p[1] * f * 0.9 + 1.3) * math.sin(p[2] * f * 1.1 + 0.4)


_patch_points = {}


def patch_index(p, seed, size=0.6):
    """Which patch a place belongs to: the nearest of a scatter of points about `size`
    apart, so a patch has one colour and a ragged outline."""
    cell = tuple(math.floor(p[a] / size) for a in range(3))
    best, found = 1e9, 0
    for d in range(27):
        key = (cell[0] + d % 3 - 1, cell[1] + d // 3 % 3 - 1, cell[2] + d // 9 - 1, seed)
        point = _patch_points.get(key)
        if point is None:
            r = random.Random("%d %d %d %d" % key)
            point = ([(key[a] + r.random()) * size for a in range(3)], r.randrange(1 << 16))
            _patch_points[key] = point
        q = sum((p[a] - point[0][a]) ** 2 for a in range(3))
        if q < best:
            best, found = q, point[1]
    return found


def rock_head(c, centre, radii, rng, seed):
    """A mass of reef rock, lumpy, grown over with algae on top."""
    cx, cy, cz = centre
    base = ROCK[seed % 3]

    def inside(p):
        q = sum(((p[a] - centre[a]) / radii[a]) ** 2 for a in range(3))
        return q <= 1.0 + 0.55 * lump(p, 7.0) + 0.25 * lump(p, 17.0)

    crust = [CORALS[k][0] for k in ("pink", "orange", "lilac", "yellow", "teal", "red")]

    def colour(p):
        top = (p[1] - cy) / radii[1]
        alg = max(0.0, min(1.0, 0.5 + 0.9 * top + 0.5 * lump(p, 11.0)))
        col = mix(tint(base, 0.85 + 0.3 * lump(p, 23.0) ** 2), ALGAE[seed % 3], alg * 0.7)
        # encrusting sponge and coralline algae: patches of pink, orange and lilac over the rock
        patch = lump(p, 6.5) + 0.5 * lump(p, 15.0)
        if patch > 0.16:
            k = patch_index(p, seed) % len(crust)
            col = mix(col, tint(crust[k], 0.9 + 0.2 * lump(p, 31.0)), min(1.0, (patch - 0.16) * 6.0))
        return col

    pad = 1.7
    paint(c, [cx - radii[0] * pad, cy - radii[1] * pad, cz - radii[2] * pad],
          [cx + radii[0] * pad, cy + radii[1] * pad, cz + radii[2] * pad], inside, colour, seed=seed)


def staghorn(c, base, height, name, rng, seed):
    """A branching colony: each branch forks, and thins, towards a lighter tip."""
    body, tip = CORALS[name]

    def branch(p, d, length, radius, depth):
        n = max(2, int(length / 0.06))
        q = p
        for s in range(n):
            nd = [d[0] + rng.uniform(-0.12, 0.12), d[1] + 0.03, d[2] + rng.uniform(-0.12, 0.12)]
            ln = math.sqrt(sum(x * x for x in nd))
            d = [x / ln for x in nd]
            r0 = radius * (1 - s / n * 0.45)
            r1 = radius * (1 - (s + 1) / n * 0.45)
            nq = [q[a] + d[a] * length / n for a in range(3)]
            col = mix(body, tip, 0.15 + 0.85 * (depth + s / n) / 4.0)
            c.limb(q, nq, r0, r1, PLAIN, col, 6, seed)
            q = nq
        if depth >= 3 or radius < 0.05:
            c.ball(q, (radius * 1.1,) * 3, PLAIN, tip, 4, seed)
            return
        for side in (-1, 1):
            a = rng.uniform(0.35, 0.7) * side
            ca, sa = math.cos(a), math.sin(a)
            nd = [d[0] * ca - d[2] * sa, d[1] * 0.8 + 0.1, d[0] * sa + d[2] * ca]
            ln = math.sqrt(sum(x * x for x in nd))
            branch(q, [x / ln for x in nd], length * 0.78, max(0.048, radius * 0.82), depth + 1)

    for t in range(rng.choice((2, 3, 4))):
        a = rng.uniform(0, math.tau)
        branch(list(base), [0.35 * math.cos(a), 1.0, 0.35 * math.sin(a)], height * 0.42, 0.085, 0)


def table_coral(c, base, radius, stalk, name, rng, seed):
    """A flat plate on a short stalk, its rim lighter and scalloped, with radial ribs."""
    body, tip = CORALS[name]
    x, y, z = base
    c.limb((x, y, z), (x, y + stalk, z), 0.05, 0.04, PLAIN, tint(body, 0.7), 5, seed)
    ph = rng.uniform(0, math.tau)

    def inside(p):
        dx, dz = p[0] - x, p[2] - z
        r = math.hypot(dx, dz)
        a = math.atan2(dz, dx)
        edge = radius * (1.0 + 0.09 * math.sin(7 * a + ph) + 0.05 * math.sin(13 * a))
        thick = 0.045 + 0.012 * math.cos(r * 9.0)
        sag = -0.04 * (r / radius) ** 2
        return r <= edge and abs(p[1] - (y + stalk + sag)) <= thick

    def colour(p):
        dx, dz = p[0] - x, p[2] - z
        r = math.hypot(dx, dz) / radius
        rib = 0.5 + 0.5 * math.sin(math.atan2(dz, dx) * 15 + r * 4)
        return mix(tint(body, 0.8 + 0.25 * rib), tip, max(0.0, r - 0.7) * 2.6)

    paint(c, [x - radius * 1.2, y + stalk - 0.2, z - radius * 1.2],
          [x + radius * 1.2, y + stalk + 0.2, z + radius * 1.2], inside, colour, seed=seed)


def brain_coral(c, centre, radius, name, seed):
    """A boulder whose surface is a maze of grooves."""
    body, tip = CORALS[name]
    x, y, z = centre

    def groove(p):
        return math.sin(p[0] * 38 + 3.2 * math.sin(p[2] * 21)) * math.sin(p[2] * 35 + 2.4 * math.sin(p[1] * 19))

    def inside(p):
        if p[1] < y - 0.02:
            return False
        r = math.sqrt(sum((p[a] - centre[a]) ** 2 for a in range(3)))
        return r <= radius * (1.0 - 0.07 * max(0.0, groove(p)))

    def colour(p):
        g = groove(p)
        return mix(tint(body, 0.7), tint(tip, 0.95), 0.5 + 0.5 * g) if g > 0 else tint(body, 0.55)

    paint(c, [x - radius, y, z - radius], [x + radius, y + radius, z + radius], inside, colour, seed=seed)


def sea_fan(c, base, height, width, yaw, name, rng, seed):
    """A flat lattice of forking veins, standing across the current."""
    body, tip = CORALS[name]
    x, y, z = base
    cy_, sy_ = math.cos(yaw), math.sin(yaw)
    ph = rng.uniform(0, 6)

    def local(p):
        dx, dz = p[0] - x, p[2] - z
        return dx * cy_ + dz * sy_, p[1] - y, -dx * sy_ + dz * cy_

    def inside(p):
        u, v, w = local(p)
        if v < 0 or abs(w) > 0.04:
            return False
        h = v / height
        if h > 1.0 or abs(u) > width * 0.5 * (0.35 + 0.65 * math.sin(min(1.0, h) * 1.45)):
            return False
        net = math.sin(u * 52 + ph + 2.0 * math.sin(v * 17)) * math.sin(v * 46 + 1.7 * math.sin(u * 23))
        return net > -0.45 or h < 0.1

    paint(c, [x - width, y, z - width], [x + width, y + height, z + width], inside,
          lambda p: mix(body, tip, min(1.0, local(p)[1] / height)), seed=seed)
    c.limb((x, y - 0.03, z), (x, y + 0.05, z), 0.03, 0.02, PLAIN, tint(body, 0.6), 4, seed)


def tube_sponge(c, base, height, radius, name, seed):
    body, tip = CORALS[name]
    x, y, z = base

    def inside(p):
        r = math.hypot(p[0] - x, p[2] - z)
        hh = p[1] - y
        wall = 0.05 + 0.01 * math.sin(hh * 40)
        return 0 <= hh <= height and radius * 0.55 <= r <= radius + wall + 0.012 * math.sin(hh * 23) \
            if hh > height * 0.12 else (0 <= hh and r <= radius)

    paint(c, [x - radius * 1.3, y, z - radius * 1.3], [x + radius * 1.3, y + height, z + radius * 1.3], inside,
          lambda p: mix(tint(body, 0.8), tip, (p[1] - y) / height * 0.8), seed=seed)


def anemone(c, base, radius, rng, seed, col=(214, 120, 170), tipc=(250, 220, 236)):
    x, y, z = base
    c.ball((x, y + 0.03, z), (radius * 0.55, 0.05, radius * 0.55), PLAIN, tint(col, 0.6), 5, seed)
    for t in range(34):
        a = t / 34 * math.tau + rng.uniform(-0.1, 0.1)
        ring = rng.choice((0.3, 0.5, 0.75))
        sx, sz = x + math.cos(a) * radius * ring * 0.6, z + math.sin(a) * radius * ring * 0.6
        ex = sx + math.cos(a) * radius * 0.5 + rng.uniform(-0.03, 0.03)
        ez = sz + math.sin(a) * radius * 0.5 + rng.uniform(-0.03, 0.03)
        c.limb((sx, y + 0.05, sz), (ex, y + 0.05 + rng.uniform(0.09, 0.17), ez), 0.03, 0.022, PLAIN, col, 6, seed)
        c.ball((ex, y + 0.05 + 0.15, ez), (0.028,) * 3, PLAIN, tipc, 3, seed)


def soft_coral(c, base, radius, name, rng, seed):
    """A leather coral: a short trunk and a crown of rounded lobes, the lobes lighter."""
    body, tip = CORALS[name]
    x, y, z = base
    c.limb((x, y, z), (x, y + radius * 0.8, z), radius * 0.28, radius * 0.22, PLAIN, tint(body, 0.75), 5, seed)
    for t in range(9):
        a = t / 9 * math.tau + rng.uniform(-0.2, 0.2)
        r = radius * rng.uniform(0.35, 0.8)
        c.ball((x + math.cos(a) * r, y + radius * rng.uniform(0.85, 1.25), z + math.sin(a) * r),
               (radius * 0.3,) * 3, PLAIN, mix(body, tip, rng.random() * 0.6), 8, seed, bumps=0.25)


def urchin(c, centre, radius, seed):
    x, y, z = centre
    c.ball(centre, (radius,) * 3, PLAIN, (30, 24, 36), 4, seed)
    n = 26
    for t in range(n):
        phi = math.acos(1 - 2 * (t + 0.5) / n)
        th = math.pi * (1 + 5 ** 0.5) * t
        d = (math.sin(phi) * math.cos(th), abs(math.cos(phi)) * 0.8 + 0.2, math.sin(phi) * math.sin(th))
        c.limb((x + d[0] * radius * 0.8, y + d[1] * radius * 0.8, z + d[2] * radius * 0.8),
               (x + d[0] * radius * 2.6, y + d[1] * radius * 2.6, z + d[2] * radius * 2.6), 0.005, 0.002,
               PLAIN, (60, 44, 70), 4, seed)


def starfish(c, centre, radius, rng, seed, col=(236, 120, 50)):
    x, y, z = centre
    a0 = rng.uniform(0, math.tau)
    for t in range(5):
        a = a0 + t * math.tau / 5
        tip = (x + math.cos(a) * radius, y + 0.012, z + math.sin(a) * radius)
        c.limb((x, y + 0.02, z), tip, 0.022, 0.006, PLAIN, mix(col, (250, 190, 120), 0.2), 8, seed)
    c.ball((x, y + 0.025, z), (0.03, 0.02, 0.03), PLAIN, tint(col, 1.1), 6, seed)


def giant_clam(c, centre, radius, yaw, rng, seed):
    """Two ridged shells, the lips of the mantle showing between them, in a blue or green."""
    x, y, z = centre
    lip = rng.choice([(40, 120, 220), (60, 170, 120), (120, 70, 200)])
    cy_, sy_ = math.cos(yaw), math.sin(yaw)

    def local(p):
        dx, dz = p[0] - x, p[2] - z
        return dx * cy_ + dz * sy_, p[1] - y, -dx * sy_ + dz * cy_

    def inside(p):
        u, v, w = local(p)
        if v < 0:
            return False
        shell = (u / radius) ** 2 + (v / (radius * 0.55)) ** 2 + (w / (radius * 0.7)) ** 2
        return shell <= 1.0 + 0.1 * math.sin(math.atan2(w, u) * 9) and not (abs(w) < 0.02 and v > 0.04 and v < radius * 0.5)

    def colour(p):
        u, v, w = local(p)
        if abs(w) < 0.05 and v > radius * 0.2:
            return lip
        return mix((176, 170, 150), (206, 202, 186), 0.5 + 0.5 * math.sin(math.atan2(w, u) * 9))

    paint(c, [x - radius * 1.3, y, z - radius * 1.3], [x + radius * 1.3, y + radius, z + radius * 1.3],
          inside, colour, seed=seed)


def seagrass(c, centre, radius, rng, seed, n=170):
    x, y, z = centre
    for t in range(n):
        a = rng.uniform(0, math.tau)
        r = radius * math.sqrt(rng.random())
        bx, bz = x + math.cos(a) * r, z + math.sin(a) * r
        h = rng.uniform(0.28, 0.6)
        lean = rng.uniform(0.04, 0.2)
        la = rng.uniform(0, math.tau)
        col = mix((70, 126, 60), (150, 176, 70), rng.random())
        p0 = (bx, y, bz)
        for s in range(1, 5):
            f = s / 4
            p1 = (bx + math.cos(la) * lean * f * f, y + h * f, bz + math.sin(la) * lean * f * f)
            c.limb(p0, p1, 0.018 * (1 - f * 0.4), 0.018 * (1 - (f + 0.25) * 0.4), PLAIN, mix(col, (200, 210, 120), f * 0.4), 6, seed)
            p0 = p1


# ------------------------------------------------------------ reef heads --
HEADS = [   # x, z, kind of head (what grows on it)
    (-22, -45, "deep"), (-14, -47, "deep"), (-7, -44, "mixed"), (-1, -46, "mixed"), (5, -44, "flat"),
    (11, -46.5, "mixed"), (18, -44, "flat"), (24, -47, "deep"), (-27, -40, "mixed"),
]
GRASS = [(-8, -39), (8, -40.5), (16, -40)]


def reef_head(n):
    x, z, kind = HEADS[n - 1]
    rng = random.Random(900 + n)
    c = Cells(0.05)
    # a head must not break the surface: in shallow water it is flatter, with smaller colonies
    depth = WATER - seabed(x, z)
    vs = max(0.45, min(1.0, (depth - 0.4) / 2.6))
    # a large rock head and three to four smaller ones round it, a reef in little
    heads = [((0.0, 0.75 * vs, 0.0), (1.7 + 0.3 * rng.random(), 0.8 * vs, 1.5 + 0.3 * rng.random()))]
    for t in range(rng.choice((3, 4))):
        a = rng.uniform(0, math.tau)
        d = rng.uniform(1.7, 2.4)
        heads.append(((math.cos(a) * d, 0.45 * vs, math.sin(a) * d),
                      (rng.uniform(0.6, 1.0), rng.uniform(0.4, 0.6) * vs, rng.uniform(0.6, 1.0))))
    for i, (cc, rr) in enumerate(heads):
        rock_head(c, cc, rr, rng, n * 7 + i)

    def surface(min_ny=0.0):
        """A place on a rock head's skin, with the way the skin faces (up is 1)."""
        cc, rr = rng.choice(heads) if rng.random() > 0.55 else heads[0]
        for _ in range(40):
            phi = rng.uniform(0.0, 1.45)
            th = rng.uniform(0, math.tau)
            d = (math.sin(phi) * math.cos(th), math.cos(phi), math.sin(phi) * math.sin(th))
            q = [d[0] / rr[0], d[1] / rr[1], d[2] / rr[2]]
            ln = math.sqrt(sum(v * v for v in q))
            nrm = [v / ln for v in q]
            if nrm[1] >= min_ny:
                return ((cc[0] + d[0] * rr[0] * 0.93, cc[1] + d[1] * rr[1] * 0.93, cc[2] + d[2] * rr[2] * 0.93),
                        nrm)
        return ((cc[0], cc[1] + rr[1] * 0.9, cc[2]), [0.0, 1.0, 0.0])

    mixes = {"deep": ["table", "fan", "fan", "stag", "stag", "brain", "tube", "tube", "urchin", "soft"],
             "mixed": ["stag", "stag", "stag", "table", "brain", "brain", "fan", "tube", "anem", "urchin", "star", "clam", "soft"],
             "flat": ["stag", "stag", "stag", "stag", "table", "table", "brain", "brain", "anem", "star", "clam", "urchin"]}[kind]
    names = list(CORALS)
    placed = []
    for t in range(rng.randint(34, 46)):
        what = rng.choice(mixes)
        for _ in range(40):
            (px, py, pz), nrm = surface(0.55 if what in ("table", "brain", "clam", "star") else 0.0)
            if all(math.dist((px, py, pz), q) > 0.34 for q in placed):
                break
        placed.append((px, py, pz))
        name = rng.choice(names)
        s = n * 31 + t
        if what == "stag":
            staghorn(c, (px, py - 0.05, pz), rng.uniform(0.7, 1.15) * vs, name, rng, s)
        elif what == "table":
            table_coral(c, (px, py - 0.05, pz), rng.uniform(0.45, 0.85), rng.uniform(0.12, 0.3) * vs, name, rng, s)
        elif what == "brain":
            brain_coral(c, (px, py - 0.05, pz), rng.uniform(0.2, 0.36), rng.choice(["yellow", "green", "teal", "orange"]), s)
        elif what == "fan":
            sea_fan(c, (px, py - 0.05, pz), rng.uniform(0.5, 0.9) * vs, rng.uniform(0.5, 0.85),
                    math.atan2(nrm[2], nrm[0]) + math.pi / 2, rng.choice(["lilac", "red", "orange", "pink"]), rng, s)
        elif what == "tube":
            tube_sponge(c, (px, py - 0.05, pz), rng.uniform(0.3, 0.6) * vs, rng.uniform(0.06, 0.1),
                        rng.choice(["orange", "lilac", "yellow", "red"]), s)
        elif what == "anem":
            anemone(c, (px, py - 0.02, pz), rng.uniform(0.2, 0.3), rng, s,
                    *rng.choice([((214, 120, 170), (250, 220, 236)), ((120, 190, 110), (230, 250, 200)),
                                 ((200, 150, 80), (250, 230, 170))]))
        elif what == "urchin":
            urchin(c, (px, py + 0.04, pz), rng.uniform(0.04, 0.06), s)
        elif what == "star":
            starfish(c, (px, py + 0.02, pz), rng.uniform(0.09, 0.15), rng, s)
        elif what == "clam":
            giant_clam(c, (px, py - 0.02, pz), rng.uniform(0.17, 0.26), rng.uniform(0, math.tau), rng, s)
        elif what == "soft":
            soft_coral(c, (px, py - 0.03, pz), rng.uniform(0.18, 0.3), name, rng, s)
    # stars, urchins and a few shells on the sand round the heads
    for t in range(rng.randint(4, 7)):
        a = rng.uniform(0, math.tau)
        d = rng.uniform(2.6, 3.4)
        sx, sz = math.cos(a) * d, math.sin(a) * d
        if t % 2:
            starfish(c, (sx, 0.02, sz), rng.uniform(0.07, 0.12), rng, n * 100 + t, rng.choice([(236, 120, 50), (206, 70, 60)]))
        else:
            urchin(c, (sx, 0.05, sz), 0.045, n * 100 + t)
    return c


def seagrass_patch(n):
    rng = random.Random(500 + n)
    c = Cells(0.03)
    seagrass(c, (0.0, 0.0, 0.0), 1.5, rng, n)
    return c


# ------------------------------------------------------------------ fish --
def fish_body(c, L, H, T, base, belly, fin, seed, stripes=(), spots=None, tail="fork", beak=False, hump=0.0):
    """A fish along +Z (nose at +L/2): a body that tapers to a stalk, a tail, a dorsal and
    two lower fins, an eye, and bands of colour (z fractions along the body)."""
    v = c.voxel
    hz = L * 0.5

    def prof(z):
        t = (z + hz) / L          # 0 tail .. 1 nose
        if not 0.0 <= t <= 1.0:
            return 0.0
        # fullest at about 60 % from the tail, a thin stalk at the tail, a blunt nose
        body = math.sin(math.pi * min(1.0, t ** 0.8)) ** 0.7
        return max(0.0, body * (1 + hump * math.sin(math.pi * t)))

    def colour(p):
        t = (p[2] + hz) / L
        col = base if p[1] > H * 0.45 else belly
        if p[1] < H * 0.3:
            col = mix(col, belly, 0.5)
        for lo, hi, scol in stripes:
            if lo <= t <= hi:
                col = scol
        if spots and math.sin(p[0] * 90) * math.sin(p[2] * 70) * math.sin(p[1] * 80) > spots[1]:
            col = spots[0]
        return col

    def inside(p):
        w = prof(p[2])
        return w > 0 and (p[0] / (T * 0.5 * w + 1e-6)) ** 2 + ((p[1] - H * 0.5) / (H * 0.5 * w + 1e-6)) ** 2 <= 1.0

    paint(c, [-T, 0, -hz], [T, H, hz], inside, colour, jitter=4, seed=seed)
    # tail fin
    tl = L * 0.26

    def tail_in(p):
        s = (-hz - p[2]) / tl
        if not 0.0 <= s <= 1.0 or abs(p[0]) > v * 1.5:
            return False
        spread = H * (0.18 + 0.5 * s)
        if tail == "fork":
            return abs(p[1] - H * 0.5) <= spread and abs(p[1] - H * 0.5) >= (0.0 if s < 0.35 else (s - 0.35) * H * 0.55)
        return abs(p[1] - H * 0.5) <= spread * 0.85

    paint(c, [-2 * v, 0, -hz - tl], [2 * v, H, -hz + v], tail_in, lambda p: fin, jitter=6, seed=seed + 1)

    def dorsal(p):
        t = (p[2] + hz) / L
        return 0.25 <= t <= 0.78 and abs(p[0]) <= v * 1.5 and \
            H * 0.82 <= p[1] <= H * (0.82 + 0.34 * math.sin(math.pi * (t - 0.25) / 0.53) ** 0.8)

    paint(c, [-2 * v, H * 0.7, -hz], [2 * v, H * 1.3, hz], dorsal, lambda p: fin, seed=seed + 2)

    def lower(p):
        t = (p[2] + hz) / L
        return 0.45 <= t <= 0.7 and abs(p[0]) <= v * 1.5 and \
            -H * 0.22 <= p[1] - H * 0.12 <= 0 and p[1] >= -H * 0.2

    paint(c, [-2 * v, -H * 0.2, -hz], [2 * v, H * 0.2, hz], lower, lambda p: fin, seed=seed + 3)
    # pectoral fins and the eye
    for s in (-1, 1):
        c.ball((s * T * 0.52, H * 0.42, hz * 0.18), (v * 0.8, H * 0.12, L * 0.09), PLAIN, fin, 4, seed + 4)
        c.ball((s * T * 0.4, H * 0.58, hz * 0.7), (v * 1.7,) * 3, PLAIN, (240, 240, 232), 0, seed)
        c.ball((s * T * 0.43, H * 0.58, hz * 0.7), (v * 1.0,) * 3, PLAIN, (14, 12, 16), 0, seed)
    if beak:
        c.limb((0, H * 0.45, hz * 0.95), (0, H * 0.4, hz * 1.12), H * 0.12, H * 0.09, PLAIN, tint(belly, 1.1), 4, seed)
    return c


def fish(kind, i):
    s = 100 * i + len(kind)
    rng = random.Random(s)
    if kind == "blue":            # a chromis: small, steel blue above, silver below, a dark tail edge
        L = 0.13 + 0.02 * rng.random()
        c = Cells(L * 0.22 / 8)           # the body eight cells thick: thinner traces black
        return fish_body(c, L, L * 0.5, L * 0.22, (60, 120, 220), (190, 214, 236), (96, 150, 232), s)
    if kind == "angel":           # a butterflyfish: a tall yellow disc, a black band through the eye
        L = 0.2 + 0.03 * rng.random()
        c = Cells(L * 0.2 / 8)
        return fish_body(c, L, L * 0.95, L * 0.2, (246, 214, 40), (250, 236, 150), (250, 226, 90), s,
                         stripes=[(0.74, 0.84, (24, 24, 30))], hump=0.1)
    if kind == "clown":           # a clownfish: orange with white bands edged in black
        L = 0.12
        c = Cells(L * 0.28 / 8)
        return fish_body(c, L, L * 0.5, L * 0.28, (244, 120, 30), (250, 150, 60), (244, 112, 28), s,
                         stripes=[(0.18, 0.26, (248, 248, 240)), (0.52, 0.6, (248, 248, 240)), (0.9, 0.96, (248, 248, 240))],
                         tail="round")
    if kind == "tang":            # a blue tang: royal blue, a black palette marking, a yellow tail
        L = 0.28 + 0.04 * rng.random()
        c = Cells(L * 0.17 / 8)
        return fish_body(c, L, L * 0.62, L * 0.17, (36, 70, 210), (60, 100, 224), (250, 214, 50), s,
                         spots=((14, 18, 40), 0.5))
    if kind == "parrot":          # a parrotfish: a big blunt head with a beak, green and blue scales
        L = 0.5 + 0.06 * rng.random()
        c = Cells(L * 0.2 / 8)
        return fish_body(c, L, L * 0.38, L * 0.2, (60, 180, 150), (210, 130, 170), (80, 160, 220), s,
                         spots=((130, 220, 120), 0.35), tail="round", beak=True, hump=0.12)
    raise KeyError(kind)


def turtle():
    c = Cells(0.02)
    rng = random.Random(77)
    shell, skin, scute = (96, 112, 54), (150, 156, 96), (62, 76, 36)
    L = 0.46

    def inside(p):
        q = (p[0] / 0.34) ** 2 + ((p[1] - 0.2) / 0.19) ** 2 + (p[2] / L) ** 2
        return q <= 1.0 and p[1] >= 0.12

    def colour(p):
        g = math.sin(p[0] * 21) * math.sin(p[2] * 17 + 1.3)
        return mix(shell, scute, 0.45 if abs(g) < 0.22 else 0.0 + 0.2 * rng.random())

    paint(c, [-0.4, 0.1, -0.5], [0.4, 0.45, 0.5], inside, colour, seed=77)
    c.ball((0.0, 0.13, 0.0), (0.27, 0.05, 0.4), PLAIN, (212, 196, 140), 6, 78)
    c.limb((0.0, 0.18, 0.4), (0.0, 0.22, 0.6), 0.07, 0.055, PLAIN, skin, 5, 79)
    c.ball((0.0, 0.225, 0.66), (0.065, 0.055, 0.085), PLAIN, skin, 5, 80)
    mirrored(lambda s: c.ball((s * 0.04, 0.245, 0.69), (0.013,) * 3, PLAIN, (16, 14, 14), 0, 81))
    mirrored(lambda s: c.limb((s * 0.28, 0.2, 0.2), (s * 0.78, 0.1, 0.06), 0.045, 0.02, PLAIN, skin, 6, 82))
    mirrored(lambda s: c.limb((s * 0.2, 0.18, -0.28), (s * 0.4, 0.12, -0.5), 0.035, 0.018, PLAIN, skin, 6, 83))
    return c


def ray():
    """An eagle ray: a dark, white-spotted diamond of wing, a head bump, a long thin tail."""
    c = Cells(0.025)
    rng = random.Random(55)
    span, length = 0.78, 0.5

    def inside(p):
        u = abs(p[0]) / span
        w = (p[2] + 0.1) / length
        edge = 1.0 - u - 0.0 * w
        reach = abs(w) <= edge * (1.0 if w > 0 else 0.7) + 0.0
        sweep = p[2] >= -0.5 * u * 0.9 - 0.3 * length
        thick = 0.05 * (1.0 - u * 0.85) + 0.012
        return u <= 1.0 and reach and sweep and 0 <= p[1] - 0.15 <= thick

    def colour(p):
        spot = math.sin(p[0] * 31) * math.sin(p[2] * 27) * math.sin(p[1] * 90)
        return (230, 232, 236) if spot > 0.84 and p[1] > 0.17 else (52, 62, 84) if p[1] > 0.16 else (214, 216, 222)

    paint(c, [-span, 0.1, -0.5], [span, 0.3, length], inside, colour, seed=55)
    c.ball((0.0, 0.17, 0.2), (0.12, 0.06, 0.25), PLAIN, (60, 70, 92), 5, 56)
    c.limb((0.0, 0.17, 0.4), (0.0, 0.17, 0.62), 0.07, 0.04, PLAIN, (60, 70, 92), 5, 57)
    mirrored(lambda s: c.ball((s * 0.08, 0.2, 0.52), (0.015,) * 3, PLAIN, (12, 12, 16), 0, 58))
    c.limb((0.0, 0.17, -0.2), (0.0, 0.14, -1.0), 0.02, 0.006, PLAIN, (46, 54, 74), 4, 59)
    return c


def fish_list():
    """Every fish: its file stem, kind, the reef head it swims above (1-based), the orbit's
    radius (m), speed (m/s), start (deg), bob (m) and its height over the sea bed."""
    out = []
    n = 0

    def add(kind, head, radius, speed, start, bob, dy):
        nonlocal n
        n += 1
        out.append(dict(stem="isle_fish_%s_%d" % (kind, n), kind=kind, head=head, radius=radius,
                        speed=speed, start=start, bob=bob, dy=dy, index=n))

    for t in range(6):                                 # a swirling school of chromis over head 4
        add("blue", 4, 1.3 + 0.12 * (t % 3), 0.55, 60 * t, 0.2, 1.1 + 0.1 * (t % 2))
    for t in range(3):                                 # and a looser one over head 5, the shallow reef
        add("blue", 5, 1.7 + 0.2 * t, 0.5, 120 * t + 20, 0.25, 0.9)
    for t, (hd, r) in enumerate([(3, 1.6), (6, 1.4), (5, 2.2), (7, 1.5)]):
        add("angel", hd, r, 0.4, 70 * t, 0.15, 0.85)
    for t in range(2):                                 # clownfish tight round an anemone
        add("clown", 5, 0.35 + 0.1 * t, 0.2, 180 * t, 0.05, 0.4)
    for t, (hd, r) in enumerate([(2, 2.2), (4, 2.6), (8, 2.1)]):
        add("tang", hd, r, 0.7, 90 * t + 10, 0.3, 1.2)
    for t, (hd, r) in enumerate([(1, 2.4), (6, 2.8)]):
        add("parrot", hd, r, 0.6, 140 * t, 0.2, 1.0)
    return out


def write_reef():
    for n in range(1, len(HEADS) + 1):
        reef_head(n).write("isle_reef_%d" % n)
    for n in range(1, len(GRASS) + 1):
        seagrass_patch(n).write("isle_seagrass_%d" % n)


def write_fish():
    for f in fish_list():
        fish(f["kind"], f["index"]).write(f["stem"])
    turtle().write("isle_turtle")
    ray().write("isle_ray")


# ----------------------------------------------------------------- world --
def entry(stem, pos, behaviour=None):
    e = {"file": "micro/%s.vxw" % stem, "role": "micro", "name": stem,
         "pos": [round(pos[0], 2), round(pos[1], 2), round(pos[2], 2)],
         "rot": 0.0, "rotX": 0.0, "rotZ": 0.0, "enabled": True}
    if behaviour:
        e["behaviour"] = behaviour
    return e


def layers():
    out = []
    ground = {}
    for n, (x, z, _) in enumerate(HEADS, 1):
        ground[n] = seabed(x, z)
        out.append(entry("isle_reef_%d" % n, (x, ground[n] - 0.12, z)))
    for n, (x, z) in enumerate(GRASS, 1):
        out.append(entry("isle_seagrass_%d" % n, (x, seabed(x, z) - 0.04, z)))
    for f in fish_list():
        x, z, _ = HEADS[f["head"] - 1]
        y = ground[f["head"]] + f["dy"]
        y = min(y, WATER - 0.9)                         # well under the surface
        out.append(entry(f["stem"], (x, y, z), "swim %.2f %.2f %d %.2f" % (f["radius"], f["speed"], f["start"], f["bob"])))
    x, z, _ = HEADS[3]
    out.append(entry("isle_turtle", (x + 3.0, ground[4] + 1.4, z - 1.5), "swim 5.5 0.45 30 0.35"))
    x, z, _ = HEADS[5]
    out.append(entry("isle_ray", (x - 2.0, ground[6] + 1.2, -45.5), "swim 3.4 0.9 200 0.3"))
    return out


def write_world():
    path = os.path.join(SCENERY, "world.json")
    text = open(path, encoding="utf-8").read()
    have = set(re.findall(r'"file": "(micro/isle_(?:reef|seagrass|fish|turtle|ray)[^"]*)"', text))
    fresh = [e for e in layers() if e["file"] not in have]
    if not fresh:
        print("world.json already lists the reef")
        return
    block = ",\n".join("\n".join("  " + line for line in json.dumps(e, indent=1).splitlines()) for e in fresh)
    marker = "  }\n ],\n \"treeCards\""
    if text.count(marker) != 1:
        raise SystemExit("world.json: cannot find the end of the layer list")
    text = text.replace(marker, "  },\n" + block + "\n ],\n \"treeCards\"", 1)
    json.loads(text)                                    # still valid
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)
    print("world.json: %d layers added" % len(fresh))


if __name__ == "__main__":
    which = sys.argv[1:] or ["reef", "fish", "world"]
    if "reef" in which:
        write_reef()
    if "fish" in which:
        write_fish()
    if "world" in which:
        write_world()
