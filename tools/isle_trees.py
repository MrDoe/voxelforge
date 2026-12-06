#!/usr/bin/env python3
"""Build the island's trees after their reference picture.

    python3 tools/make_tree_cards.py        # the leaf pictures (once)
    python3 tools/isle_trees.py [--scenery DIR]

For every line of tools/isle_trees.txt this writes
  * trunk, limbs and branches as world voxels with a rough bark (they carry
    the player's collision and the ground shadows),
  * a few small leaf cores deep in the crown (shade, and what is left of the
    crown with textures off),
  * the leaves themselves as photo cards in tree_cards.bin, named by the
    "treeCards" entry it puts into world.json.
It replaces the layers isle_forest, isle_jungle, isle_palms and isle_barn_tree
(the high crown that dapples the barn's front), leaving out whatever would
reach into the barn or the cottage. The moss tufts of the generator house
(isle_genhouse.moss_cards) go into the same card file. Run it after tools/isle_barn.py, with the
game closed.
"""
import argparse
import json
import math
import os
import random
import re
import struct
import sys

sys.dont_write_bytecode = True
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import isle_barn as barn  # noqa: E402  where the buildings stand
from isle_buildings import index, write_layer  # noqa: E402
import isle_genhouse  # noqa: E402
from isle_nature import terrain  # noqa: E402

SITES = os.path.join(ROOT, "tools", "isle_trees.txt")
CARD_FILE = "tree_cards.bin"
VOXEL, HALF = 0.1, 51.2
WOOD, SOIL = 6, 2
# The few leaf voxels inside the crowns. Texture slot 57 is surfelize.hpp's
# kShadowOnlyTex: they cast shade but are not drawn (drawn, a lone voxel is a
# big pale dot among the leaf cards).
LEAF, UNSEEN = 8, 57
# bark: textured slots the scenery binds (53 grey-brown stone reads as old,
# furrowed bark; 17 is the warm brown bark)
GREY_BARK, BROWN_BARK, DARK_BARK = 6, 38, 53
SMALL = 5.1                        # lower trees grow as olives


def add(a, b, s=1.0):
    return (a[0] + b[0] * s, a[1] + b[1] * s, a[2] + b[2] * s)


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def unit(v):
    n = math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2) or 1.0
    return (v[0] / n, v[1] / n, v[2] / n)


def jolt(rng, s):
    return (rng.uniform(-s, s), rng.uniform(-s, s), rng.uniform(-s, s))


class Layer:
    def __init__(self):
        self.cells = {}

    def put(self, i, j, k, mat, rgb, tex=0):
        if tex == GREY_BARK and (i * 7 + j * 3 + k * 11 + (j // 3) * 5) % 7 == 0:
            tex = DARK_BARK                       # flecks of lichen-grey
        old = self.cells.get((i, j, k))
        if old and old[0] == WOOD and old[6] != UNSEEN and tex == UNSEEN:
            return
        self.cells[(i, j, k)] = [mat, rgb[0], rgb[1], rgb[2], 60, 220, tex]

    def limb(self, a, b, ra, rb, tex, rng, knots=0.0):
        """A tapered, slightly knotty bar of wood from a to b."""
        n = max(1, int(math.dist(a, b) / 0.06))
        for s in range(n + 1):
            t = s / n
            c = add(a, sub(b, a), t)
            r = ra + (rb - ra) * t + (rng.uniform(-knots, knots) if knots else 0.0)
            m = int(r / VOXEL) + 1
            ci, cj, ck = index(c[0]), index(c[1]), index(c[2])
            for di in range(-m, m + 1):
                for dj in range(-m, m + 1):
                    for dk in range(-m, m + 1):
                        p = ((ci + di + 0.5) * VOXEL - HALF, (cj + dj + 0.5) * VOXEL - HALF,
                             (ck + dk + 0.5) * VOXEL - HALF)
                        if math.dist(p, c) <= max(r, 0.062):
                            shade = rng.randint(-10, 10)
                            self.put(ci + di, cj + dj, ck + dk, WOOD,
                                     (112 + shade, 94 + shade, 74 + shade), tex)

    def shade(self, c, r, rng):
        """A ragged ball of dark leaf cells deep in a crown, for a tree whose
        shadow has to be dense."""
        ci, cj, ck = index(c[0]), index(c[1]), index(c[2])
        m = int(r / VOXEL) + 1
        for di in range(-m, m + 1):
            for dj in range(-m, m + 1):
                for dk in range(-m, m + 1):
                    if math.hypot(di, dj * 1.3, dk) * VOXEL <= r and rng.random() < 0.6:
                        s = rng.randint(-8, 8)
                        self.put(ci + di, cj + dj, ck + dk, LEAF, (38 + s, 56 + s, 24 + s), UNSEEN)

    def specks(self, c, r, count, rng):
        """Single leaf cells scattered deep in a crown: they dapple the ground
        and are too small to be seen among the cards."""
        for _ in range(count):
            p = [c[a] + rng.uniform(-r, r) for a in range(3)]
            s = rng.randint(-8, 8)
            self.put(index(p[0]), index(p[1]), index(p[2]), LEAF, (38 + s, 56 + s, 24 + s), UNSEEN)

    def mound(self, x, y, z):
        ci, cj, ck = index(x), index(y), index(z)
        for di in range(-4, 5):
            for dk in range(-4, 5):
                if di * di + dk * dk <= 16:
                    for dj in range(-3, 1):
                        key = (ci + di, cj + dj, ck + dk)
                        if key not in self.cells:
                            self.put(*key, SOIL, (86, 60, 34))


class Cards:
    def __init__(self, layers):
        self.layers = layers
        self.out = []

    def bark(self, picture, a, b, wa, wb, v, openness=1.0, tint=(0.86, 0.84, 0.82)):
        """A length of limb from a (width wa) to b (width wb); returns the
        picture's v at its far end, so that the next length carries on."""
        axis = sub(b, a)
        long = math.sqrt(sum(c * c for c in axis))
        if long < 0.03:
            return v
        run = long / (1.4 * max(0.5 * (wa + wb), 0.12))   # one picture a few widths
        self.out.append((*a, 1000.0 + self.layers[picture], *(c * 1.08 for c in axis), wa,
                         wb, v, run * 1.08, openness, *tint, 0.0))
        return v + run

    def add(self, picture, base, axis, width, normal, openness, tint, flutter):
        self.out.append((*base, float(self.layers[picture]), *axis, width,
                         *unit(normal), openness, *tint, flutter))


def spray(cards, rng, picture, at, crown, radii, size, tint):
    """One card of leaves near `at`, in a crown centred at `crown`."""
    outward = sub(at, crown)
    depth = math.sqrt(sum((outward[i] / radii[i]) ** 2 for i in range(3)))
    openness = min(1.0, 0.42 + 0.6 * depth + 0.12 * max(0.0, outward[1] / radii[1]))
    # leaves hang outwards and down from their twig
    axis = unit(add(add(unit(outward), (0.0, -0.75, 0.0)), jolt(rng, 0.9)))
    long = size * rng.uniform(0.8, 1.2)
    base = add(add(at, jolt(rng, size * 0.25)), axis, -long * 0.45)
    shade = rng.uniform(0.86, 1.16)
    cards.add(picture, base, (axis[0] * long, axis[1] * long, axis[2] * long), long * 0.95,
              add(unit(outward), jolt(rng, 0.45)), openness,
              (tint[0] * shade, tint[1] * shade, tint[2] * shade), 0.02)


def wood(layer, cards, rng, a, b, ra, rb, v=0.0, openness=1.0, picture="bark_old",
         tint=(0.86, 0.84, 0.82)):
    """A limb: bark cards for the eye, thinner voxel wood inside them."""
    if max(ra, rb) >= 0.11:       # thinner wood has no voxels: they would show
        layer.limb(a, b, ra * 0.62, rb * 0.62, GREY_BARK, rng)
    pieces = max(1, int(math.dist(a, b) / 0.3))
    for k in range(pieces):
        p, q = add(a, sub(b, a), k / pieces), add(a, sub(b, a), (k + 1) / pieces)
        wa, wb = ra + (rb - ra) * k / pieces, ra + (rb - ra) * (k + 1) / pieces
        v = cards.bark(picture, p, q, 2.15 * wa, 2.15 * wb, v, openness, tint)
    return v


def branch(layer, cards, rng, start, goal, r0, r1, bend):
    """A limb from start to goal in three bent lengths; returns its points."""
    pts = [start]
    for t in (0.34, 0.67):
        pts.append(add(add(start, sub(goal, start), t), jolt(rng, bend)))
    pts.append(goal)
    v = rng.random()
    for i, (a, b) in enumerate(zip(pts, pts[1:])):
        v = wood(layer, cards, rng, a, b, r0 + (r1 - r0) * i / 3, r0 + (r1 - r0) * (i + 1) / 3,
                 v, 0.8)
    return pts


def crown_point(rng, centre, radii, low=0.35):
    """A point in the crown, mostly in its outer shell."""
    while True:
        d = (rng.uniform(-1, 1), rng.uniform(-0.85, 1), rng.uniform(-1, 1))
        n = math.sqrt(d[0] ** 2 + d[1] ** 2 + d[2] ** 2)
        if low <= n <= 1.0:
            return tuple(centre[i] + d[i] * radii[i] for i in range(3))


def trunk_cards(cards, foot, mid, fork, r0):
    """The trunk's bark from below the ground to the fork: one curve drawn
    towards `mid`, thickening smoothly to its foot. Short sideways lengths
    would show as flat bands, and an end at ground level as a box."""
    def point(t):
        return tuple((1 - t) ** 2 * foot[i] + 2 * t * (1 - t) * mid[i] + t * t * fork[i]
                     for i in range(3))

    def radius(h, t):
        return r0 * (1.0 - 0.1 * t + 0.45 * max(0.0, 1.0 - h / 0.6) ** 2)

    pieces = max(3, int(math.dist(foot, fork) / 0.17))
    pts = [(foot[0], foot[1] - 0.55, foot[2])] + [point(k / pieces) for k in range(pieces + 1)]
    at = [0.0] + [k / pieces for k in range(pieces + 1)]
    v = 0.0
    for k in range(len(pts) - 1):
        wa, wb = (2.15 * radius(max(0.0, pts[j][1] - foot[1]), at[j]) for j in (k, k + 1))
        v = cards.bark("bark_old", pts[k], pts[k + 1], wa, wb, v)


def broadleaf(layer, cards, rng, x, y, z, height, spread, kind, dapples=False):
    """A trunk that forks and a crown of leaf sprays on crooked limbs."""
    olive = kind == "olive"
    great = kind == "great"
    if olive:
        fork_h, r0 = rng.uniform(0.75, 1.05), 0.2
        radii = (spread, max(0.8, height * 0.27), spread)
    elif great:
        fork_h, r0 = height * 0.36, 0.27
        radii = (spread * 0.88, height * 0.3, spread * 0.88)
    else:
        fork_h, r0 = min(2.2, height * 0.34), 0.22
        radii = (spread * 0.82, height * 0.28, spread * 0.82)
    centre = (x, y + height - radii[1] - 0.15, z)
    lean = (rng.uniform(-0.2, 0.2), 0.0, rng.uniform(-0.2, 0.2))
    fork = (x + lean[0], y + fork_h, z + lean[2])
    bend = 0.14 if olive else 0.07
    mid = add(((x + fork[0]) / 2, (y + fork[1]) / 2, (z + fork[2]) / 2), jolt(rng, bend))
    # the voxel wood; its cards are laid by trunk_cards() as one smooth stem
    flare = (x, y + 0.35, z)
    unused = Cards(cards.layers)
    wood(layer, unused, rng, (x, y - 0.2, z), flare, r0 * 1.45, r0 * 1.08)
    wood(layer, unused, rng, flare, mid, r0 * 1.08, r0)
    wood(layer, unused, rng, mid, fork, r0, r0 * 0.9)
    trunk_cards(cards, (x, y, z), mid, fork, r0)
    for k in range(5):                                      # roots flaring out
        a = k * 1.257 + rng.uniform(-0.3, 0.3)
        wood(layer, cards, rng, (x, y + 0.25, z),
             (x + math.cos(a) * r0 * 2.2, y - 0.1, z + math.sin(a) * r0 * 2.2), r0 * 0.55, 0.04)

    limbs = 2 if great else 3
    tips = []
    turn = rng.uniform(0, math.tau)
    for k in range(limbs):
        a = turn + k * math.tau / limbs + rng.uniform(-0.4, 0.4)
        if great:
            # two tall stems side by side, as in the picture
            end = (centre[0] + math.cos(a) * spread * 0.28, centre[1] + radii[1] * rng.uniform(0.2, 0.55),
                   centre[2] + math.sin(a) * spread * 0.28)
        else:
            end = (centre[0] + math.cos(a) * spread * 0.5, centre[1] + radii[1] * rng.uniform(-0.2, 0.35),
                   centre[2] + math.sin(a) * spread * 0.5)
        pts = branch(layer, cards, rng, fork, end, r0 * (0.72 if great else 0.62), 0.06, bend * 1.4)
        tips.append(pts[-1])
        # side branches along the limb
        for j in range(5 if great else 3):
            t = rng.uniform(0.3, 0.95)
            seg = min(2, int(t * 3))
            start = add(pts[seg], sub(pts[seg + 1], pts[seg]), t * 3 - seg)
            goal = crown_point(rng, centre, radii, 0.6)
            if math.dist(start, goal) > radii[0] * 1.3:
                goal = add(start, sub(goal, start), 0.7)
            sub_pts = branch(layer, cards, rng, start, goal, 0.065, 0.025, bend)
            tips.append(sub_pts[-1])
            tips.append(sub_pts[2])

    if kind == "dead":
        return
    picture = "leaves_olive" if olive else "leaves_broad"
    tint = ((0.6, 0.66, 0.54) if olive else
            rng.choice(((0.8, 0.88, 0.66), (0.92, 0.9, 0.64), (0.7, 0.84, 0.68))))
    size = 0.42 if olive else 0.46
    volume = radii[0] * radii[1] * radii[2]
    clumps = list(tips)
    clumps += [crown_point(rng, centre, radii, 0.55) for _ in range(int(volume * (2.5 if great else 7)))]
    for n, c in enumerate(clumps):
        for _ in range(7):
            spray(cards, rng, picture, add(c, jolt(rng, 0.26)), centre, radii, size, tint)
        if dapples and n % 2 == 0:      # these trees shade the barn's front
            layer.shade(add(centre, sub(c, centre), 0.6), 0.34, rng)
        elif n % 2 == 0:                # deep in: it dapples the ground
            layer.specks(add(centre, sub(c, centre), 0.45), 0.3, 3, rng)


def palm(layer, cards, rng, x, y, z, height, reach):
    """A date palm: a straight stout trunk patterned with old leaf bases, a
    swollen head and a round of long fronds, rising above and hanging below."""
    lean = (rng.uniform(-0.25, 0.25), rng.uniform(-0.25, 0.25))
    top = (x + lean[0], y + height, z + lean[1])
    def spine(t):
        return (x + lean[0] * t * t, y + height * t, z + lean[1] * t * t)

    v = rng.random()
    wood(layer, cards, rng, (x, y - 0.2, z), spine(0.06), 0.34, 0.25, v, 1.0, "bark_palm")
    pieces = int((height * 0.94) / 0.34)
    for k in range(pieces):
        t0, t1 = 0.06 + 0.94 * k / pieces, 0.06 + 0.94 * (k + 1) / pieces
        v = wood(layer, cards, rng, spine(t0), spine(t1), 0.25 - 0.04 * t0, 0.25 - 0.04 * t1,
                 v, 1.0, "bark_palm")
    # the swollen head, bristling with the stubs of cut fronds
    wood(layer, cards, rng, (top[0], top[1] - 0.55, top[2]), (top[0], top[1] - 0.15, top[2]),
         0.23, 0.4, 0.0, 1.0, "bark_palm", (1.15, 1.0, 0.85))
    wood(layer, cards, rng, (top[0], top[1] - 0.15, top[2]), (top[0], top[1] + 0.3, top[2]),
         0.4, 0.18, 0.3, 0.8, "bark_palm", (1.1, 1.0, 0.75))
    for k in range(26):
        a = k * 2.4
        h = top[1] - 0.45 + 0.6 * k / 26.0
        wood(layer, cards, rng, (top[0] + math.cos(a) * 0.2, h, top[2] + math.sin(a) * 0.2),
             (top[0] + math.cos(a) * 0.44, h + 0.26, top[2] + math.sin(a) * 0.44), 0.07, 0.03,
             rng.random(), 0.9, "bark_palm", (1.25, 1.05, 0.8))

    fronds = 64
    for f in range(fronds):
        a = f * 2.39996 + rng.uniform(-0.15, 0.15)
        up = f / (fronds - 1.0)                       # 0 lowest, 1 highest
        rise = math.radians(-8 + 86 * up + rng.uniform(-8, 8))
        long = reach * (1.05 - 0.28 * up * up) * rng.uniform(0.88, 1.08)
        droop = long * (0.55 - 0.3 * up) * rng.uniform(0.8, 1.25)
        flat = (math.cos(a), math.sin(a))

        def point(s):
            return (top[0] + flat[0] * math.cos(rise) * long * s,
                    top[1] + 0.2 + math.sin(rise) * long * s - droop * s * s,
                    top[2] + flat[1] * math.cos(rise) * long * s)

        tint = (rng.uniform(0.74, 0.98), rng.uniform(0.76, 0.92), rng.uniform(0.66, 0.9))
        if up < 0.12 and rng.random() < 0.6:
            tint = (1.35, 0.95, 0.55)                 # an old, yellowing frond
        pieces = 6
        for k in range(pieces):
            s0, s1 = k / pieces, (k + 1.18) / pieces
            p, q = point(s0), point(s1)
            width = 0.66 * math.sin(math.pi * (0.16 + 0.76 * (k + 0.5) / pieces))
            cards.add("palm_frond", p, sub(q, p), width,
                      (flat[0] * 0.5, 0.65 + 0.35 * up, flat[1] * 0.5),
                      min(1.0, 0.62 + 0.4 * s0 + 0.2 * up), tint, 0.012 + 0.05 * s0)


def coconut(layer, cards, rng, x, y, z, height, reach):
    """The palm the player climbs: a straight, slim, smooth grey trunk (it
    must not lean: game.json climbables follow it) and long hanging fronds.
    The nuts are a game prop under the crown."""
    v = rng.random()
    pale = (0.86, 0.84, 0.76)
    wood(layer, cards, rng, (x, y - 0.2, z), (x, y + 0.4, z), 0.24, 0.17, v, 1.0, "bark_palm", pale)
    pieces = int((height - 0.4) / 0.34)
    for k in range(pieces):
        a, b = y + 0.4 + (height - 0.4) * k / pieces, y + 0.4 + (height - 0.4) * (k + 1) / pieces
        r = 0.17 - 0.05 * k / pieces
        if a - y < 2.2:           # within reach: voxels to walk against
            v = wood(layer, cards, rng, (x, a, z), (x, b, z), r, r - 0.05 / pieces, v, 1.0,
                     "bark_palm", pale)
        else:                     # higher up the bark card alone
            v = cards.bark("bark_palm", (x, a, z), (x, b, z), 2.15 * r,
                           2.15 * (r - 0.05 / pieces), v, 1.0, pale)
    top = y + height
    cards.bark("bark_palm", (x, top - 0.1, z), (x, top + 0.35, z), 0.43, 0.215, 0.0, 0.8,
               (0.8, 0.9, 0.55))
    fronds = 30
    for f in range(fronds):
        a = f * 2.39996 + rng.uniform(-0.15, 0.15)
        up = f / (fronds - 1.0)
        rise = math.radians(2 + 70 * up + rng.uniform(-8, 8))
        long = reach * rng.uniform(0.9, 1.1)
        droop = long * (0.75 - 0.35 * up) * rng.uniform(0.85, 1.2)
        flat = (math.cos(a), math.sin(a))

        def point(s):
            return (x + flat[0] * math.cos(rise) * long * s,
                    top + 0.2 + math.sin(rise) * long * s - droop * s * s,
                    z + flat[1] * math.cos(rise) * long * s)

        tint = (rng.uniform(0.9, 1.15), rng.uniform(0.95, 1.1), rng.uniform(0.6, 0.8))
        pieces_f = 6
        for k in range(pieces_f):
            s0, s1 = k / pieces_f, (k + 1.18) / pieces_f
            p, q = point(s0), point(s1)
            width = 0.8 * math.sin(math.pi * (0.16 + 0.76 * (k + 0.5) / pieces_f))
            cards.add("palm_frond", p, sub(q, p), width,
                      (flat[0] * 0.5, 0.65 + 0.35 * up, flat[1] * 0.5),
                      min(1.0, 0.65 + 0.4 * s0 + 0.2 * up), tint, 0.012 + 0.06 * s0)


# ------------------------------------------------------------------ the island
def load_sites():
    out = []
    with open(SITES, encoding="utf-8") as fh:
        for line in fh:
            if line.strip() and not line.startswith("#"):
                layer, x, z, kind, height, crown, seed = line.split()
                out.append((layer, float(x), float(z), kind, float(height), float(crown), int(seed)))
    return out


def in_building(p):
    """Inside the room of the barn or of the cottage (isle_barn.clear_trees)."""
    x, y, z = p
    in_barn = (barn.ORIGIN_X - barn.RIGHT - 0.3 <= x <= barn.ORIGIN_X - barn.LEFT + 0.3 and
               barn.ORIGIN_Z - 0.7 <= z <= barn.ORIGIN_Z + barn.BACK + 0.4 and
               barn.FLOOR_Y - 0.1 <= y <= 11.0)
    in_cottage = -19.8 <= x <= -13.4 and -10.2 <= z <= -1.8 and 2.0 <= y <= 8.0
    return in_barn or in_cottage


def build(card_layers):
    layers, cards = {}, Cards(card_layers)
    for name, x, z, kind, height, crown, seed in load_sites():
        layer = layers.setdefault(name, Layer())
        rng = random.Random(7000 + seed)
        y = terrain(x, z) + 0.18          # the heightmap reads 0.2 m low
        if kind == "palm":
            palm(layer, cards, rng, x, y, z, height, crown)
        elif kind == "coconut":
            coconut(layer, cards, rng, x, y, z, height, crown)
        else:
            if kind not in ("great", "dead"):
                kind = "olive" if height < SMALL else "broad"
            broadleaf(layer, cards, rng, x, y, z, height, min(max(crown, 1.2), 2.8), kind,
                      101 <= seed <= 104)
        layer.mound(x, y - 0.18, z)
    for layer in layers.values():
        gone = [k for k in layer.cells
                if in_building(tuple((k[a] + 0.5) * VOXEL - HALF for a in range(3)))]
        for k in gone:
            del layer.cells[k]
    cards.out = [c for c in cards.out
                 if not in_building((c[0] + c[4] * 0.5, c[1] + c[5] * 0.5, c[2] + c[6] * 0.5))]
    return layers, cards.out


def barn_crown(layer, cards):
    """isle_barn.tree(): its voxels stay where they are, because their shadow
    on the barn was fitted to a picture; darkened, with leaf cards around."""
    clumps = []
    rng = random.Random(5101)
    for key, c in barn.tree(clumps).items():
        if c[0] == WOOD:
            layer.cells[key] = c
        else:
            s = rng.randint(-8, 8)
            layer.put(*key, LEAF, (38 + s, 56 + s, 24 + s), UNSEEN)
    centre, radii = (-12.4, 10.2, -9.6), (3.3, 1.5, 2.7)
    wood(Layer(), cards, rng, (-13.0, 1.9, -10.5), (-12.9, 7.2, -10.2), 0.29, 0.2)
    for at, r in clumps:
        for _ in range(11):
            d = unit(jolt(rng, 1.0))
            spray(cards, rng, "leaves_broad", add(at, d, r), centre, radii, 0.5,
                  (0.86, 0.9, 0.68))


def parsed(text):
    return json.loads("\n".join(l for l in text.split("\n") if not l.lstrip().startswith("//")))


def with_tree_cards(text, pictures):
    """The world file with its "treeCards" entry, otherwise as written: only
    that entry's own line is added or replaced."""
    want = {"file": CARD_FILE, "cards": pictures}
    if parsed(text).get("treeCards") == want:
        return text
    line = '  "treeCards": ' + json.dumps(want) + ","
    out, found = re.subn(r'(?m)^[ \t]*"treeCards":[ \t]*\{[^{}\n]*\},?$', lambda _: line, text)
    if not found:
        at = text.index("{") + 1
        out = text[:at] + "\n" + line + text[at:]
    if parsed(out).get("treeCards") != want:
        raise SystemExit('world.json: write its "treeCards" entry on one line')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    scenery = os.path.abspath(ap.parse_args().scenery)
    with open(os.path.join(ROOT, "assets", "textures", "cards", "cards.json"), encoding="utf-8") as fh:
        card_layers = json.load(fh)["cards"]
    layers, cards = build(card_layers)
    over = Cards(card_layers)
    barn_crown(layers.setdefault("isle_barn_tree", Layer()), over)
    for moss in isle_genhouse.moss_cards():
        over.add(*moss)
    cards += over.out

    manifest = os.path.join(scenery, "world.json")
    with open(manifest, encoding="utf-8") as fh:
        before = fh.read()
    for name, layer in sorted(layers.items()):
        write_layer(scenery, name, layer.cells)
    with open(os.path.join(scenery, CARD_FILE + ".tmp"), "wb") as fh:
        for c in cards:
            fh.write(struct.pack("<16f", *c))
    os.replace(os.path.join(scenery, CARD_FILE + ".tmp"), os.path.join(scenery, CARD_FILE))
    print("%d leaf cards" % len(cards))

    # the layer writers re-format the world file: keep its own layout
    with open(manifest, encoding="utf-8") as fh:
        after = fh.read()
    a, b = parsed(before), parsed(after)
    if {k: v for k, v in a.items() if k != "layers"} == {k: v for k, v in b.items() if k != "layers"} \
            and [l["name"] for l in a["layers"]] == [l["name"] for l in b["layers"]]:
        after = before
    else:
        print("note: the world file changed in more than layout; kept as written")
    after = with_tree_cards(after, ["leaves_broad", "leaves_olive", "palm_frond",
                                      "bark_old", "bark_palm"])
    with open(manifest + ".tmp", "w", encoding="utf-8") as fh:
        fh.write(after)
    os.replace(manifest + ".tmp", manifest)


if __name__ == "__main__":
    main()
