#!/usr/bin/env python3
"""The coral reef south of LighthouseIsle: a channel of pale sand between two walls of
coral, after the target pictures of 2026-12-07, with its fish.

    python3 tools/isle_reef.py [reef] [fish] [world]     (default: all three)

Needs build/vf_microvox. Everything is generated from fixed seeds, so a rerun gives the
same files. `world` replaces the reef's entries in world.json and touches no others.

Coordinates: a place in the world is (x, y, z); an object is built round an anchor and the
manifest's "pos" is its min corner (tools/isle_micro.py Cells.write shifts the cells there).
Cells carry a surface pattern that the micro shader draws on them (micro_shade.glsl):
1 brain ridges, 2 polyps, 3 pores, 4 grain, 5 veins.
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
CEILING = WATER - 0.28    # nothing grows higher than this
HM_WORLD, HM_MIN, HM_MAX = 102.4, -8.0, 24.0
BRAIN, POLYPS, PORES, GRAIN, VEINS = 1, 2, 3, 4, 5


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
    u = min(n - 1.001, max(0.0, (x / HM_WORLD + 0.5) * (n - 1)))
    v = min(n - 1.001, max(0.0, (z / HM_WORLD + 0.5) * (n - 1)))
    i, j = int(u), int(v)
    fu, fv = u - i, v - j
    h = (px[i, j] * (1 - fu) + px[i + 1, j] * fu) * (1 - fv) + \
        (px[i, j + 1] * (1 - fu) + px[i + 1, j + 1] * fu) * fv
    return HM_MIN + h / 65535.0 * (HM_MAX - HM_MIN)


# ------------------------------------------------------------- the basics --
def tint(rgb, k):
    return tuple(max(0, min(255, int(c * k))) for c in rgb)


def mix(a, b, t):
    t = max(0.0, min(1.0, t))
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


def add(a, b, s=1.0):
    return (a[0] + b[0] * s, a[1] + b[1] * s, a[2] + b[2] * s)


def unit(v):
    n = math.sqrt(sum(x * x for x in v)) or 1.0
    return (v[0] / n, v[1] / n, v[2] / n)


_patch_points = {}


def patch_index(p, seed, size=0.45):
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
        q = (p[0] - point[0][0]) ** 2 + (p[1] - point[0][1]) ** 2 + (p[2] - point[0][2]) ** 2
        if q < best:
            best, found = q, point[1]
    return found


# --------------------------------------------------------------- colonies --
# Each grows at `base` (its foot) and stays under `top` (a height in the same frame).
# Radii are at least 0.028 m: thinner parts fall apart on the lattice and trace black.

def bush(c, base, r, body, tip, rng, seed):
    """A tight dome of short upturned branches, pale at the tips (acropora)."""
    c.pattern = GRAIN
    c.ball(add(base, (0, r * 0.18, 0)), (r * 0.55, r * 0.32, r * 0.55), PLAIN, tint(body, 0.9), 6, seed)
    n = int(26 + r * 110)
    for t in range(n):
        phi = math.acos(1 - 0.98 * (t + 0.5) / n)        # spread over the upper dome
        th = math.pi * (1 + 5 ** 0.5) * t + rng.uniform(-0.2, 0.2)
        d = (math.sin(phi) * math.cos(th), math.cos(phi) * 0.8 + 0.25, math.sin(phi) * math.sin(th))
        d = unit(d)
        a = add(base, (d[0] * r * 0.3, r * 0.15 + d[1] * r * 0.15, d[2] * r * 0.3))
        b = add(base, (d[0] * r, r * 0.1 + d[1] * r * 0.95, d[2] * r))
        c.limb(a, add(a, (b[0] - a[0], b[1] - a[1], b[2] - a[2]), 0.7), 0.034, 0.030, PLAIN, body, 10, seed)
        c.limb(add(a, (b[0] - a[0], b[1] - a[1], b[2] - a[2]), 0.7), b, 0.030, 0.026, PLAIN,
               mix(body, tip, 0.85), 8, seed)
    c.pattern = 0


def pillar(c, base, height, body, tip, rng, seed, radius=0.085):
    """Tall knobbly sponges that fork once or twice, rounded at the ends."""
    c.pattern = PORES

    def stem(p, d, length, rad, depth):
        n = max(2, int(length / 0.11))
        q = p
        for s in range(n):
            d = unit((d[0] + rng.uniform(-0.16, 0.16), d[1] + 0.12, d[2] + rng.uniform(-0.16, 0.16)))
            nq = add(q, d, length / n)
            col = mix(body, tip, (nq[1] - base[1]) / height)
            c.limb(q, nq, rad, rad * 0.97, PLAIN, col, 7, seed)
            if rng.random() < 0.45:                          # a knob
                k = unit((rng.uniform(-1, 1), rng.uniform(-0.3, 0.6), rng.uniform(-1, 1)))
                c.ball(add(nq, k, rad * 0.9), (rad * 0.55,) * 3, PLAIN, col, 7, seed)
            q = nq
        c.ball(q, (rad * 1.08,) * 3, PLAIN, mix(body, tip, (q[1] - base[1]) / height + 0.25), 6, seed)
        if depth < 1 and rad > 0.05:
            for side in (-1, 1):
                a = rng.uniform(0.5, 1.0) * side
                stem(add(p, (q[0] - p[0], q[1] - p[1], q[2] - p[2]), rng.uniform(0.4, 0.75)),
                     unit((math.sin(a) * 0.9, 0.55, math.cos(a * 3) * 0.5)), length * 0.5, rad * 0.82, depth + 1)

    for t in range(rng.randint(2, 4)):
        a = rng.uniform(0, math.tau)
        stem(add(base, (math.cos(a) * 0.1, 0, math.sin(a) * 0.1)),
             unit((math.cos(a) * 0.35, 1.0, math.sin(a) * 0.35)),
             height * rng.uniform(0.6, 0.95), radius * rng.uniform(0.8, 1.1), 0)
    c.pattern = 0


def fingers(c, base, height, body, tip, rng, seed):
    """A clump of thick blunt fingers, some forked."""
    c.pattern = PORES
    for t in range(rng.randint(7, 11)):
        a = t * 2.39996 + rng.uniform(-0.3, 0.3)
        spread = rng.uniform(0.04, 0.22)
        foot = add(base, (math.cos(a) * spread * 0.6, 0, math.sin(a) * spread * 0.6))
        h = height * rng.uniform(0.45, 1.0)
        mid = add(foot, (math.cos(a) * spread, h * 0.55, math.sin(a) * spread))
        end = add(mid, (math.cos(a) * spread * 0.35 + rng.uniform(-0.06, 0.06), h * 0.45,
                        math.sin(a) * spread * 0.35 + rng.uniform(-0.06, 0.06)))
        c.limb(foot, mid, 0.062, 0.052, PLAIN, tint(body, 0.9), 9, seed)
        c.limb(mid, end, 0.052, 0.045, PLAIN, body, 9, seed)
        c.ball(end, (0.05,) * 3, PLAIN, mix(body, tip, 0.9), 6, seed)
        if rng.random() < 0.5:
            side = add(mid, (rng.uniform(-0.12, 0.12), h * 0.28, rng.uniform(-0.12, 0.12)))
            c.limb(mid, side, 0.042, 0.036, PLAIN, mix(body, tip, 0.4), 8, seed)
            c.ball(side, (0.042,) * 3, PLAIN, tip, 6, seed)
    c.pattern = 0


def plate(c, centre, radius, body, tip, rng, seed, thick=0.036):
    """One ruffled table: scalloped rim, pale edge, a little cupped."""
    x, y, z = centre
    ph, ph2 = rng.uniform(0, math.tau), rng.uniform(0, math.tau)
    tilt_x, tilt_z = rng.uniform(-0.12, 0.12), rng.uniform(-0.12, 0.12)

    def surface(p):
        dx, dz = p[0] - x, p[2] - z
        r = math.hypot(dx, dz)
        a = math.atan2(dz, dx)
        edge = radius * (1.0 + 0.13 * math.sin(5 * a + ph) + 0.07 * math.sin(11 * a + ph2))
        h = y + 0.16 * radius * (r / radius) ** 2 + 0.028 * math.sin(7 * a + ph2) * (r / radius) \
            + tilt_x * dx + tilt_z * dz
        return r / edge, h

    def inside(p):
        f, h = surface(p)
        return f <= 1.0 and abs(p[1] - h) <= thick

    def colour(p):
        f, _ = surface(p)
        ring = 0.9 + 0.12 * math.sin(f * 17 + ph)
        return mix(tint(body, ring), tip, (f - 0.72) * 3.2)

    paint(c, [x - radius * 1.25, y - 0.12, z - radius * 1.25], [x + radius * 1.25, y + 0.3, z + radius * 1.25],
          inside, colour, seed=seed)


def table_stack(c, base, radius, body, tip, rng, seed, top):
    """Two to four tables one over another on short stalks, the big ones low."""
    c.pattern = POLYPS
    foot = base
    r = radius
    for t in range(rng.randint(2, 4)):
        a = rng.uniform(0, math.tau)
        head = add(foot, (math.cos(a) * r * 0.45, rng.uniform(0.12, 0.2), math.sin(a) * r * 0.45))
        if head[1] + 0.12 > top:
            break
        c.limb(foot, head, 0.07, 0.055, PLAIN, tint(body, 0.85), 6, seed)
        plate(c, head, r, body, tip, rng, seed + t)
        foot = head
        r *= rng.uniform(0.7, 0.85)
    c.pattern = 0


def tubes(c, base, height, body, tip, rng, seed):
    """A bunch of open tube sponges with dark mouths."""
    c.pattern = GRAIN
    for t in range(rng.randint(4, 7)):
        a = t * 2.39996
        off = rng.uniform(0.03, 0.16)
        foot = add(base, (math.cos(a) * off * 0.5, 0, math.sin(a) * off * 0.5))
        h = height * rng.uniform(0.5, 1.0)
        lean = (math.cos(a) * off / max(h, 0.1), math.sin(a) * off / max(h, 0.1))
        rad = rng.uniform(0.06, 0.085)

        def axis(hh):
            f = hh / h
            return foot[0] + lean[0] * h * f * f, foot[2] + lean[1] * h * f * f

        def dist(p):
            hh = p[1] - foot[1]
            ax, az = axis(max(0.0, min(h, hh)))
            return hh, math.hypot(p[0] - ax, p[2] - az)

        def inside(p):
            hh, d = dist(p)
            if not 0 <= hh <= h:
                return False
            outer = rad * (0.85 + 0.15 * hh / h) + 0.006 * math.sin(hh * 55)
            if hh > h - 0.05:
                outer += 0.014                                   # a flared lip
            return d <= outer and (hh < h * 0.2 or d >= outer - 0.036)

        def colour(p):
            hh, d = dist(p)
            if d < rad - 0.02 and hh > h * 0.5:
                return tint(body, 0.32)                          # inside the mouth
            return mix(tint(body, 0.85), tip, (hh / h - 0.55) * 2.2)

        paint(c, [foot[0] - 0.3, foot[1], foot[2] - 0.3], [foot[0] + 0.3, foot[1] + h, foot[2] + 0.3],
              inside, colour, seed=seed + t)
    c.pattern = 0


def brain(c, base, r, body, rng, seed):
    """A massive dome; the ridges are the shader's."""
    c.pattern = BRAIN
    x, y, z = base
    squash = rng.uniform(0.7, 0.95)

    def inside(p):
        q = (p[0] - x) ** 2 + ((p[1] - y) / squash) ** 2 + (p[2] - z) ** 2
        return q <= (r * (1.0 + 0.1 * lump(p, 11.0))) ** 2 and p[1] >= y - 0.06

    paint(c, [x - r * 1.2, y - 0.06, z - r * 1.2], [x + r * 1.2, y + r * 1.15, z + r * 1.2], inside,
          lambda p: mix(tint(body, 0.8), tint(body, 1.18), (p[1] - y) / r), seed=seed)
    c.pattern = 0


def lettuce(c, base, r, body, tip, rng, seed):
    """Ruffled leaves of coral standing round a middle."""
    c.pattern = VEINS
    x, y, z = base
    n = rng.randint(4, 6)
    for i in range(n):
        a = i * math.tau / n + rng.uniform(-0.3, 0.3)
        ca, sa = math.cos(a), math.sin(a)
        h = r * rng.uniform(0.7, 1.15)
        ph = rng.uniform(0, math.tau)

        def local(p):
            dx, dz = p[0] - x, p[2] - z
            return dx * ca + dz * sa, p[1] - y, -dx * sa + dz * ca

        def inside(p):
            u, v, w = local(p)               # u out from the middle, v up, w across
            if u < 0.03 or u > r:
                return False
            wide = r * 0.62 * math.sin(min(1.0, u / r) * 2.6 + 0.3)
            if abs(w) > wide:
                return False
            mid = h * (u / r) ** 0.7 + 0.045 * math.sin(w * 30 + ph) * (u / r)
            return abs(v - mid) <= 0.035

        paint(c, [x - r, y - 0.05, z - r], [x + r, y + h + 0.1, z + r], inside,
              lambda p: mix(body, tip, (local(p)[0] / r - 0.6) * 2.4), seed=seed + i)
    c.ball(add(base, (0, 0.06, 0)), (r * 0.25, 0.09, r * 0.25), PLAIN, tint(body, 0.6), 6, seed)
    c.pattern = 0


def whips(c, base, height, body, tip, rng, seed):
    """Sea whips: long thin curving strands."""
    c.pattern = GRAIN
    for t in range(rng.randint(8, 13)):
        a = rng.uniform(0, math.tau)
        lean = rng.uniform(0.1, 0.4)
        h = height * rng.uniform(0.6, 1.0)
        p = add(base, (math.cos(a) * 0.05, 0, math.sin(a) * 0.05))
        wob = rng.uniform(0, math.tau)
        n = max(4, int(h / 0.12))
        for s in range(1, n + 1):
            f = s / n
            q = (base[0] + math.cos(a) * lean * f + 0.045 * math.sin(f * 7 + wob),
                 base[1] + h * f, base[2] + math.sin(a) * lean * f + 0.045 * math.cos(f * 6 + wob))
            c.limb(p, q, 0.029, 0.027, PLAIN, mix(body, tip, f), 9, seed)
            p = q
    c.pattern = 0


def fan(c, base, height, width, yaw, body, tip, rng, seed):
    """A flat lattice of forking veins, standing across the current."""
    x, y, z = base
    ca, sa = math.cos(yaw), math.sin(yaw)
    ph = rng.uniform(0, 6)

    def local(p):
        dx, dz = p[0] - x, p[2] - z
        return dx * ca + dz * sa, p[1] - y, -dx * sa + dz * ca

    def inside(p):
        u, v, w = local(p)
        if v < 0 or abs(w) > 0.03:
            return False
        h = v / height
        if h > 1.0 or abs(u) > width * 0.5 * (0.3 + 0.7 * math.sin(min(1.0, h) * 1.5)):
            return False
        ray = math.sin(math.atan2(u, v + 0.15) * 34 + ph + 1.5 * math.sin(v * 13))
        ring = math.sin(math.hypot(u, v + 0.15) * 48 + 1.2 * math.sin(u * 19))
        return ray > 0.35 or ring > 0.55 or h < 0.1

    paint(c, [x - width * 0.6, y, z - width * 0.6], [x + width * 0.6, y + height, z + width * 0.6], inside,
          lambda p: mix(body, tip, local(p)[1] / height), seed=seed)
    c.limb((x, y - 0.04, z), (x, y + 0.08, z), 0.045, 0.03, PLAIN, tint(body, 0.6), 4, seed)


def cauliflower(c, base, r, body, tip, rng, seed):
    """A knot of small round heads."""
    c.pattern = POLYPS
    for t in range(int(10 + r * 50)):
        a = t * 2.39996
        rr = r * math.sqrt((t + 0.5) / (10 + r * 50))
        h = r * 0.75 * math.sqrt(max(0.0, 1 - (rr / r) ** 2)) + rng.uniform(-0.02, 0.03)
        p = add(base, (math.cos(a) * rr, h, math.sin(a) * rr))
        c.limb(add(base, (math.cos(a) * rr * 0.4, 0.02, math.sin(a) * rr * 0.4)), p, 0.045, 0.04, PLAIN,
               tint(body, 0.75), 7, seed)
        c.ball(p, (rng.uniform(0.045, 0.065),) * 3, PLAIN, mix(body, tip, rng.random() * 0.7), 9, seed)
    c.pattern = 0


def anemone(c, base, radius, rng, seed, col, tipc):
    x, y, z = base
    c.ball((x, y + 0.03, z), (radius * 0.55, 0.05, radius * 0.55), PLAIN, tint(col, 0.6), 5, seed)
    for t in range(40):
        a = t * 2.39996
        ring = math.sqrt((t + 0.5) / 40)
        sx, sz = x + math.cos(a) * radius * ring * 0.55, z + math.sin(a) * radius * ring * 0.55
        ex = sx + math.cos(a) * radius * 0.45 + rng.uniform(-0.03, 0.03)
        ez = sz + math.sin(a) * radius * 0.45 + rng.uniform(-0.03, 0.03)
        ey = y + 0.05 + rng.uniform(0.09, 0.18)
        c.limb((sx, y + 0.05, sz), (ex, ey, ez), 0.03, 0.028, PLAIN, col, 6, seed)
        c.ball((ex, ey, ez), (0.033,) * 3, PLAIN, tipc, 3, seed)


def starfish(c, centre, radius, rng, seed, col=(236, 120, 50)):
    x, y, z = centre
    a0 = rng.uniform(0, math.tau)
    for t in range(5):
        a = a0 + t * math.tau / 5
        tip = (x + math.cos(a) * radius, y + 0.015, z + math.sin(a) * radius)
        c.limb((x, y + 0.02, z), tip, 0.032, 0.018, PLAIN, mix(col, (250, 190, 120), 0.2), 8, seed)
    c.ball((x, y + 0.025, z), (0.045, 0.03, 0.045), PLAIN, tint(col, 1.1), 6, seed)


def pebbles(c, centre, spread, rng, seed, n=8):
    """Bits of broken coral and shell on the sand."""
    for t in range(n):
        p = add(centre, (rng.uniform(-spread, spread), 0.0, rng.uniform(-spread, spread)))
        col = rng.choice([(196, 176, 150), (150, 110, 100), (120, 130, 110), (205, 190, 170)])
        c.ball(p, (rng.uniform(0.03, 0.06), 0.03, rng.uniform(0.03, 0.06)), PLAIN, col, 8, seed)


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
            c.limb(p0, p1, 0.018 * (1 - f * 0.4), 0.018 * (1 - (f + 0.25) * 0.4), PLAIN,
                   mix(col, (200, 210, 120), f * 0.4), 6, seed)
            p0 = p1


# ------------------------------------------------------------- the walls --
# The channel runs down the slope, from the shallows off the beach out to the drop into the
# blue, so a swimmer sees it level from side to side: a wall west of it (blues and greens)
# and one east (reds), each with a second row behind. The bed falls from about 2 m to 5 m.
CHANNEL_X = -8.0
# (mix of life, centre x, centre z, True when the channel lies east of it)
WALLS = [("west", -10.05, -41.7, True), ("west", -10.20, -44.4, True), ("west", -9.95, -47.1, True),
         ("west", -10.15, -49.5, True), ("east", -5.95, -41.9, False), ("east", -5.75, -44.6, False),
         ("east", -6.05, -47.3, False), ("east", -5.85, -49.5, False),
         ("west", -12.8, -44.0, True), ("west", -12.9, -48.0, True),
         ("east", -3.2, -43.8, False), ("east", -3.1, -47.8, False)]
HALF_ALONG, HALF_ACROSS = 1.65, 1.35
GRASS = [(0, -39), (8, -40.5), (16, -40)]


def colony(what, c, base, size, top, rng, seed):
    """One colony of a kind."""
    room = max(0.15, top - base[1])
    s = size
    if what == "blue_sponge":
        pillar(c, base, min(room, 1.5 * s), (44, 78, 176), (112, 150, 232), rng, seed)
    elif what == "green_sponge":
        pillar(c, base, min(room, 1.25 * s), (66, 128, 84), (160, 205, 128), rng, seed, 0.095)
    elif what == "green_fingers":
        fingers(c, base, min(room, 0.8 * s), (92, 140, 62), (196, 222, 120), rng, seed)
    elif what == "purple_fingers":
        fingers(c, base, min(room, 0.65 * s), (110, 80, 150), (205, 170, 230), rng, seed)
    elif what == "red_table":
        table_stack(c, base, rng.uniform(0.3, 0.5) * s, (206, 50, 52), (255, 138, 112), rng, seed, top)
    elif what == "orange_table":
        table_stack(c, base, 0.45 * s, (222, 96, 40), (255, 176, 112), rng, seed, top)
    elif what == "pink_tubes":
        tubes(c, base, min(room, 0.75 * s), (190, 72, 126), (246, 146, 190), rng, seed)
    elif what == "brain_green":
        brain(c, base, min(room, 0.36 * s), (72, 128, 66), rng, seed)
    elif what == "brain_brown":
        brain(c, base, min(room, 0.30 * s), (150, 104, 58), rng, seed)
    elif what == "lettuce_olive":
        lettuce(c, base, min(room, 0.55 * s), (122, 116, 66), (208, 198, 140), rng, seed)
    elif what == "lettuce_grey":
        lettuce(c, base, min(room, 0.50 * s), (82, 100, 128), (160, 184, 205), rng, seed)
    elif what in ("bush_blue", "bush_green", "bush_beige", "bush_purple", "bush_teal", "bush_red"):
        body, tip = {"bush_blue": ((50, 82, 168), (150, 186, 248)), "bush_green": ((62, 132, 52), (196, 232, 112)),
                     "bush_beige": ((150, 112, 90), (236, 218, 196)), "bush_purple": ((94, 66, 146), (200, 172, 240)),
                     "bush_teal": ((38, 124, 118), (150, 232, 208)), "bush_red": ((192, 44, 52), (255, 134, 112))}[what]
        bush(c, base, min(room, 0.27 * s), body, tip, rng, seed)
    elif what == "cauliflower":
        cauliflower(c, base, min(room, 0.26 * s), (146, 82, 62), (216, 148, 116), rng, seed)
    elif what == "rose":
        cauliflower(c, base, min(room, 0.22 * s), (200, 38, 82), (255, 104, 134), rng, seed)
    elif what == "whips":
        whips(c, base, min(room, 1.35 * s), (86, 76, 36), (190, 170, 84), rng, seed)
    elif what == "fan":
        body, tip = rng.choice([((150, 60, 66), (224, 140, 128)), ((112, 82, 150), (196, 166, 226)),
                                ((156, 128, 100), (232, 214, 190))])
        fan(c, base, min(room, 1.0 * s), 0.85 * s, rng.uniform(-0.5, 0.5), body, tip, rng, seed)
    elif what == "anemone":
        anemone(c, base, 0.24 * s, rng, seed,
                *rng.choice([((206, 104, 158), (250, 214, 232)), ((108, 176, 100), (226, 250, 196)),
                             ((196, 142, 72), (250, 228, 164))]))
    elif what == "star":
        starfish(c, base, rng.uniform(0.09, 0.14), rng, seed, rng.choice([(236, 120, 50), (206, 70, 60)]))
    else:
        raise KeyError(what)


# what grows on which side: (kind, share). Tall things stand at the back, small ones in front.
BACK = {"west": [("blue_sponge", 3), ("green_sponge", 3), ("whips", 3), ("fan", 2), ("lettuce_grey", 1),
                  ("pink_tubes", 1)],
        "east": [("red_table", 4), ("orange_table", 2), ("green_sponge", 2), ("whips", 3), ("fan", 2),
                  ("blue_sponge", 1)]}
MIDDLE = {"west": [("lettuce_olive", 2), ("lettuce_grey", 2), ("green_fingers", 3), ("pink_tubes", 2),
                    ("brain_green", 1), ("purple_fingers", 2), ("cauliflower", 1)],
          "east": [("red_table", 6), ("orange_table", 3), ("cauliflower", 2), ("brain_brown", 1),
                    ("brain_green", 1), ("rose", 2), ("pink_tubes", 1)]}
FRONT = {"west": [("bush_blue", 3), ("bush_green", 3), ("bush_beige", 2), ("bush_purple", 2), ("bush_teal", 2),
                   ("anemone", 2), ("brain_green", 1), ("star", 1)],
         "east": [("bush_red", 4), ("red_table", 2), ("bush_beige", 2), ("bush_teal", 1), ("rose", 3),
                   ("anemone", 3), ("brain_brown", 2), ("brain_green", 1), ("bush_purple", 2), ("star", 1)]}


def choose(rng, table):
    total = sum(w for _, w in table)
    pick = rng.uniform(0, total)
    for what, w in table:
        pick -= w
        if pick <= 0:
            return what
    return table[-1][0]


def laid(c, channel_east):
    """The cells grown along local x, turned a quarter into the world (exact on the lattice)."""
    out = Cells(c.voxel)
    for (i, j, k), cell in c.cells.items():
        key = (-k - 1 if channel_east else k, j, -i - 1)
        out.cells[key] = cell
        if (i, j, k) in c.patterns:
            out.patterns[key] = c.patterns[(i, j, k)]
    return out


def segment(n):
    """One stretch of a wall: a mound of rock that follows the bed, thick with colonies.
    It is grown along local x with the channel at local -z, then laid into the world.
    Returns the cells and the world place of their local origin."""
    side, cx, cz, channel_east = WALLS[n]
    rng = random.Random(100 + n)
    c = Cells(0.03)
    base_y = seabed(cx, cz)
    turn = -1.0 if channel_east else 1.0

    def ground(lx, lz):                            # local x runs south, local z across
        return seabed(cx + turn * lz, cz - lx) - base_y

    top = CEILING - base_y
    height = {"west": 1.35, "east": 1.45}[side]
    ph = rng.uniform(0, math.tau)

    def crest(lx, lz):
        """The mound's skin above the bed, or None outside it."""
        u, w = lx / HALF_ALONG, lz / HALF_ACROSS          # w: -1 at the channel, +1 at the back
        if abs(u) > 1.0 or abs(w) > 1.0:
            return None
        along = max(0.0, 1.0 - u ** 4)
        rise = 0.12 + 0.88 * min(1.0, max(0.0, (w + 1.0) / 1.5)) ** 1.3
        rise *= 1.0 - 0.5 * max(0.0, w - 0.7) / 0.3
        h = height * along * rise * (1.0 + 0.28 * math.sin(lx * 3.1 + ph) * math.sin(lz * 4.3 + ph * 2))
        if along * (1.0 - w * w * 0.3) < 0.12 + 0.1 * math.sin(lx * 7 + lz * 9):
            return None
        return min(h, top - ground(lx, lz) - 0.25)

    # the rock: a shell 0.12 m thick, mottled and crusted over
    crust = [(150, 62, 86), (170, 100, 52), (108, 80, 140), (52, 108, 100), (140, 52, 56), (96, 112, 56)]
    v = c.voxel
    for i in range(math.floor(-HALF_ALONG / v), math.ceil(HALF_ALONG / v)):
        for k in range(math.floor(-HALF_ACROSS / v), math.ceil(HALF_ACROSS / v)):
            lx, lz = (i + 0.5) * v, (k + 0.5) * v
            h = crest(lx, lz)
            if h is None or h <= 0.02:
                continue
            g = ground(lx, lz)
            edge = [crest(lx + dx, lz + dz) for dx, dz in ((0.12, 0), (-0.12, 0), (0, 0.12), (0, -0.12))]
            floor = g - 0.1 if any(e is None for e in edge) else g + min(h, min(e for e in edge)) - 0.14
            for j in range(math.floor(floor / v), math.ceil((g + h) / v)):
                p = (lx, (j + 0.5) * v, lz)
                if p[1] > g + h + 0.035 * lump(p, 19.0):
                    continue
                col = mix((66, 58, 66), (112, 98, 84), 0.5 + 0.9 * lump(p, 8.0))
                patch = lump(p, 5.5) + 0.5 * lump(p, 13.0)
                if patch > 0.08:
                    col = mix(col, crust[patch_index(p, n) % len(crust)],
                              min(1.0, (patch - 0.08) * 7.0))
                c.pattern = GRAIN
                c.put(i, j, k, PLAIN, col, 9, n)
    c.pattern = 0

    # the colonies: back row, middle, front, each spaced out on the mound's skin
    placed = []

    def sow(table, count, w_lo, w_hi, gap, size_lo, size_hi):
        made = 0
        for attempt in range(count * 30):
            if made >= count:
                return
            lx = rng.uniform(-HALF_ALONG * 0.93, HALF_ALONG * 0.93)
            w = rng.uniform(w_lo, w_hi)
            lz = w * HALF_ACROSS
            h = crest(lx, lz)
            if h is None or any((lx - a) ** 2 + (lz - b) ** 2 < (gap + s) ** 2 * 0.25 for a, b, s in placed):
                continue
            placed.append((lx, lz, gap))
            made += 1
            what = choose(rng, table[side])
            foot = (lx, ground(lx, lz) + h - 0.07, lz)
            colony(what, c, foot, rng.uniform(size_lo, size_hi), top, rng, 1000 * n + len(placed))

    sow(BACK, 8, 0.1, 0.85, 0.5, 1.0, 1.5)
    sow(MIDDLE, 12, -0.45, 0.35, 0.42, 0.8, 1.25)
    sow(FRONT, 20, -0.98, -0.25, 0.27, 0.8, 1.35)
    # rubble and a few small things out on the sand towards the channel
    for t in range(4):
        lx = rng.uniform(-HALF_ALONG, HALF_ALONG)
        lz = -(HALF_ACROSS + rng.uniform(0.0, 0.3))
        spot = (lx, ground(lx, lz) + 0.01, lz)
        pebbles(c, spot, 0.2, rng, 3000 + t, 5)
        if t % 2 == 0:
            colony(choose(rng, [("bush_beige", 1), ("star", 2), ("bush_teal", 1)]),
                   c, spot, rng.uniform(0.45, 0.7), top, rng, 4000 + t)
    return laid(c, channel_east), (cx, base_y, cz)


def seagrass_patch(n):
    rng = random.Random(500 + n)
    c = Cells(0.03)
    seagrass(c, (0.0, 0.0, 0.0), 1.5, rng, n)
    x, z = GRASS[n - 1]
    return c, (x, seabed(x, z) - 0.04, z)


def wall_list():
    """(file stem, index) of every wall segment."""
    return [("isle_reef_%d" % (i + 1), i) for i in range(len(WALLS))]


# ------------------------------------------------------------------ fish --
def fish_body(c, L, H, T, base, belly, fin, seed, stripes=(), spots=None, tail="fork", beak=False, hump=0.0,
              banner=None):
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
    if banner:                      # a long streamer from the back
        c.limb((0, H * 1.0, hz * 0.05), (0, H * 1.55, -hz * 0.75), v * 1.6, v * 1.2, PLAIN, banner, 3, seed + 5)
    # pectoral fins and the eye
    for s in (-1, 1):
        c.ball((s * T * 0.52, H * 0.42, hz * 0.18), (v * 0.8, H * 0.12, L * 0.09), PLAIN, fin, 4, seed + 4)
        c.ball((s * T * 0.4, H * 0.58, hz * 0.7), (v * 1.7,) * 3, PLAIN, (240, 240, 232), 0, seed)
        c.ball((s * T * 0.43, H * 0.58, hz * 0.7), (v * 1.0,) * 3, PLAIN, (14, 12, 16), 0, seed)
    if beak:
        c.limb((0, H * 0.45, hz * 0.95), (0, H * 0.4, hz * 1.12), H * 0.12, H * 0.09, PLAIN, tint(belly, 1.1), 4, seed)
    return c


def shark():
    """A reef shark: grey above, white below, a tall back fin, a crescent tail."""
    c = Cells(0.025)
    L, H, T = 1.55, 0.30, 0.24
    hz = L * 0.5
    grey, belly, dark = (98, 112, 124), (214, 220, 222), (62, 72, 84)

    def prof(z):
        t = (z + hz) / L
        if not 0.0 <= t <= 1.0:
            return 0.0
        return max(0.0, math.sin(math.pi * min(1.0, t ** 0.9 * 0.97 + 0.015)) ** 0.85)

    def inside(p):
        w = prof(p[2])
        return w > 0.04 and (p[0] / (T * 0.5 * w + 0.012)) ** 2 + ((p[1] - 0.3) / (H * 0.5 * w + 0.012)) ** 2 <= 1.0

    paint(c, [-T, 0.1, -hz], [T, 0.5, hz], inside,
          lambda p: belly if p[1] < 0.3 - 0.03 * prof(p[2]) else grey, jitter=3, seed=9)

    def sheet(outline, col, seed):
        """A fin in the y-z plane from a triangle (z, y) corners."""
        (az, ay), (bz, by), (dz, dy) = outline

        def inside_tri(p):
            if abs(p[0]) > 0.028:
                return False
            s = []
            for (z1, y1), (z2, y2) in (((az, ay), (bz, by)), ((bz, by), (dz, dy)), ((dz, dy), (az, ay))):
                s.append((z2 - z1) * (p[1] - y1) - (y2 - y1) * (p[2] - z1))
            return all(v >= 0 for v in s) or all(v <= 0 for v in s)

        paint(c, [-0.05, min(ay, by, dy), min(az, bz, dz)], [0.05, max(ay, by, dy), max(az, bz, dz)],
              inside_tri, lambda p: col, seed=seed)

    sheet(((0.18, 0.42), (-0.08, 0.64), (-0.1, 0.42)), grey, 10)           # back fin
    sheet(((-0.70, 0.31), (-1.02, 0.58), (-0.84, 0.31)), dark, 11)         # tail, upper
    sheet(((-0.70, 0.31), (-0.96, 0.13), (-0.82, 0.31)), dark, 12)         # tail, lower
    sheet(((-0.40, 0.38), (-0.56, 0.47), (-0.52, 0.37)), grey, 13)         # small back fin
    mirrored(lambda s: c.limb((s * 0.09, 0.24, 0.22), (s * 0.40, 0.13, -0.02), 0.035, 0.02, PLAIN, grey, 3, 14))
    mirrored(lambda s: c.ball((s * 0.075, 0.33, 0.60), (0.022,) * 3, PLAIN, (12, 14, 18), 0, 15))
    return c


def fish(kind, i):
    s = 100 * i + len(kind)
    rng = random.Random(s)
    black, white, yellow = (18, 18, 24), (246, 246, 236), (250, 212, 36)
    if kind == "banner":          # the black, white and yellow school with streamers
        L = 0.19 + 0.025 * rng.random()
        c = Cells(L * 0.2 / 8)
        return fish_body(c, L, L * 0.9, L * 0.2, white, white, yellow, s, hump=0.08, banner=white,
                         stripes=[(0.0, 0.14, yellow), (0.28, 0.46, black), (0.46, 0.60, white),
                                  (0.60, 0.76, black), (0.90, 1.0, yellow)])
    if kind == "blue":            # a chromis: small, steel blue above, silver below
        L = 0.11 + 0.02 * rng.random()
        c = Cells(L * 0.22 / 8)           # the body eight cells thick: thinner traces black
        return fish_body(c, L, L * 0.5, L * 0.22, (30, 90, 226), (120, 180, 240), (70, 140, 238), s)
    if kind == "anthias":         # tiny and orange, in clouds over the coral
        L = 0.085 + 0.015 * rng.random()
        c = Cells(L * 0.24 / 8)
        return fish_body(c, L, L * 0.45, L * 0.24, (250, 112, 36), (250, 168, 70), (250, 128, 80), s)
    if kind == "angel":           # an angelfish: tall, yellow and blue with a dark mask
        L = 0.22 + 0.03 * rng.random()
        c = Cells(L * 0.2 / 8)
        return fish_body(c, L, L * 0.82, L * 0.2, (40, 96, 190), (246, 206, 40), (250, 220, 60), s,
                         stripes=[(0.0, 0.16, yellow), (0.74, 0.84, black), (0.84, 0.9, (90, 190, 220))], hump=0.1)
    if kind == "clown":           # a clownfish: orange with white bands edged in black
        L = 0.13
        c = Cells(L * 0.28 / 8)
        return fish_body(c, L, L * 0.5, L * 0.28, (246, 106, 22), (250, 134, 40), (244, 100, 20), s, tail="round",
                         stripes=[(0.15, 0.18, black), (0.18, 0.26, white), (0.26, 0.29, black),
                                  (0.49, 0.52, black), (0.52, 0.62, white), (0.62, 0.65, black),
                                  (0.82, 0.90, white)])
    if kind == "grouper":         # a big heavy-headed fish, mottled
        L = 0.72
        c = Cells(L * 0.26 / 12)
        return fish_body(c, L, L * 0.40, L * 0.26, (86, 96, 74), (150, 146, 118), (70, 78, 60), s,
                         spots=((40, 48, 40), 0.22), tail="round", beak=True, hump=0.14)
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
    span, length = 0.78, 0.5

    def inside(p):
        u = abs(p[0]) / span
        w = (p[2] + 0.1) / length
        reach = abs(w) <= (1.0 - u) * (1.0 if w > 0 else 0.7)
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
    """Every fish: file stem, kind, the middle of its circle (x, y, z), radius (m), speed
    (m/s), start (deg) and bob (m)."""
    out = []

    def one(kind, x, y, z, radius, speed, start, bob):
        n = len(out) + 1
        y = min(y, WATER - 0.45)
        out.append(dict(stem="isle_fish_%s_%d" % (kind, n), kind=kind, pos=(x, y, z), radius=radius,
                        speed=speed, start=start % 360, bob=bob, index=n))

    # the striped school over the channel ahead, bunched on a slow circle
    for t in range(11):
        one("banner", CHANNEL_X + 0.14 * (t % 3), -2.55 - 0.12 * (t % 5), -45.4 + 0.1 * (t % 4),
            0.9 + 0.09 * (t % 4), 0.28, 11 * t, 0.08)
    for t in range(4):                                  # clownfish close by the east wall
        one("clown", -6.8, -2.75 - 0.14 * (t % 2), -43.0 - 0.35 * t, 0.22 + 0.07 * t, 0.17, 95 * t, 0.05)
    for t in range(9):                                  # orange clouds over the west wall
        one("anthias", -9.5 - 0.25 * (t % 3), -1.8 - 0.16 * (t % 4), -43.2 - 1.2 * (t % 3),
            0.35 + 0.06 * t, 0.3, 47 * t, 0.12)
    for t in range(6):                                  # blue chromis along both walls
        one("blue", -9.3 if t % 2 else -6.7, -2.4 - 0.25 * (t % 3), -42.0 - 1.5 * t, 0.45 + 0.07 * t, 0.4,
            61 * t, 0.15)
    one("angel", -8.4, -2.45, -42.6, 0.55, 0.22, 30, 0.1)
    one("angel", -7.4, -3.1, -44.2, 0.7, 0.24, 210, 0.1)
    one("grouper", -6.7, -3.7, -46.6, 0.5, 0.12, 300, 0.05)
    return out


def swimmers():
    """The big ones: (stem, build, (x, y, z), behaviour)."""
    # the last number is how far the body beats from side to side (a small fish: 0.17)
    return [("isle_turtle", turtle, (-15.0, -2.8, -46.0), "swim 3.0 0.45 30 0.30 0.025"),
            ("isle_ray", ray, (-2.0, -3.0, -46.0), "swim 3.4 0.8 200 0.25 0.0"),
            ("isle_shark", shark, (-6.5, -2.2, -47.2), "swim 3.6 0.65 150 0.20 0.06")]


# ----------------------------------------------------------------- world --
def entry(stem, pos, behaviour=None):
    e = {"file": "micro/%s.vxw" % stem, "role": "micro", "name": stem,
         "pos": [round(pos[0], 3), round(pos[1], 3), round(pos[2], 3)],
         "rot": 0.0, "rotX": 0.0, "rotZ": 0.0, "enabled": True}
    if behaviour:
        e["behaviour"] = behaviour
    return e


PLACES = os.path.join(SCENERY, "micro", "isle_reef_places.json")


def write_reef():
    """Writes the reef's cells and notes where each object's min corner belongs."""
    places = {}

    def emit(c, anchor, stem):
        lo = c.origin()
        c.write(stem)
        places[stem] = [anchor[a] + lo[a] * c.voxel for a in range(3)]

    for stem, n in wall_list():
        c, anchor = segment(n)
        emit(c, anchor, stem)
    for n in range(1, len(GRASS) + 1):
        c, anchor = seagrass_patch(n)
        emit(c, anchor, "isle_seagrass_%d" % n)
    with open(PLACES, "w", encoding="utf-8") as fh:
        json.dump(places, fh, indent=1)


def write_fish():
    for f in fish_list():
        fish(f["kind"], f["index"]).write(f["stem"])
    for stem, build, _, _ in swimmers():
        build().write(stem)


def layers():
    with open(PLACES, encoding="utf-8") as fh:
        places = json.load(fh)
    out = [entry(stem, places[stem]) for stem, _ in wall_list()]
    out += [entry("isle_seagrass_%d" % n, places["isle_seagrass_%d" % n]) for n in range(1, len(GRASS) + 1)]
    for f in fish_list():
        out.append(entry(f["stem"], f["pos"], "swim %.2f %.2f %d %.2f" % (f["radius"], f["speed"], f["start"], f["bob"])))
    out += [entry(stem, pos, behaviour) for stem, _, pos, behaviour in swimmers()]
    return out


REEF_FILE = re.compile(r"micro/isle_(?:reef|seagrass|fish|turtle|ray|shark)")


def write_world():
    """Replaces the reef's layers in world.json; every other entry keeps its text."""
    path = os.path.join(SCENERY, "world.json")
    text = open(path, encoding="utf-8").read()
    start = text.index("[", text.index('"layers"')) + 1
    decoder = json.JSONDecoder()
    at, kept = start, []
    while True:
        while text[at] in " \n\t,":
            at += 1
        if text[at] == "]":
            break
        obj, end = decoder.raw_decode(text, at)
        if not REEF_FILE.match(obj.get("file", "")):
            kept.append(text[at:end])
        at = end
    fresh = ["\n".join(("  " if i else "") + line for i, line in enumerate(json.dumps(e, indent=1).splitlines()))
             for e in layers()]
    text = text[:start] + "\n  " + ",\n  ".join(kept + fresh) + "\n " + text[at:]
    json.loads(text)                                    # still valid
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)
    gone = [name for name in os.listdir(os.path.join(SCENERY, "micro"))
            if REEF_FILE.match("micro/" + name) and name.endswith(".vxw")
            and "micro/" + name not in {e["file"] for e in layers()}]
    print("world.json: %d reef layers; no longer used: %s" % (len(fresh), " ".join(sorted(gone)) or "none"))


if __name__ == "__main__":
    which = sys.argv[1:] or ["reef", "fish", "world"]
    if "reef" in which:
        write_reef()
    if "fish" in which:
        write_fish()
    if "world" in which:
        write_world()
