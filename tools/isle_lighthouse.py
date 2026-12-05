#!/usr/bin/env python3
"""Dress LighthouseIsle's lighthouse after its reference picture.

    VF_SCENERY=LighthouseIsle python3 tools/isle_nature.py --only isle_lighthouse
    python3 tools/isle_lanterns.py --only isle_lighthouse
    python3 tools/isle_lighthouse.py [--scenery DIR]

The first command writes the voxel core (walls, floors, stairs, lamp). This one
adds what one sees: fine meshes with their voxel fields, registered in
world.json. Run with the game closed. A second run rebuilds the same tower.

The reference's viewpoint, in the world:
--cam 27.05 2.9 -21.28 27.05 9.86 -4.95

Coordinates here: `a` is the angle atan2(z, x) about the tower's axis, `phi`
the same measured from the south face (+ towards the right of someone looking
at the door), `h` the height above the door sill.
"""
import argparse
import json
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isle_nature as nature  # noqa: E402  the core's layout
from isle_barn import ground_heights, jitter, mesh_triangles, voxelise  # noqa: E402
from isle_buildings import read_layer, to_cells, write_layer  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# textured materials the scenery already binds (world.json)
# (9 to 15 glow: never use one of them as a material here)
PALE, SANDY, GREY, SPECK, MOSSY_STONE, RUBBLE = 37, 3, 4, 5, 39, 53
CONCRETE, MOSS, CRAG, SOIL, THATCH = 5, 18, 35, 2, 19
BRICK_RED, DEEP_RED = 7, 44
# The tower's own brick. Slot 23 held a second binding of gravel.png, which
# only the gravel path used: the path is pointed at slot 4 (the same picture).
LH_BRICK, PLAIN_GRAVEL = 23, 4
BRICK_TEXTURE, BRICK_SCALE = "textures/isle_lh_brick.png", 1.1
IRON, CAP, WOOD = 45, 5, 38
TONE = {PALE: (190, 180, 158), SANDY: (192, 172, 142), GREY: (142, 134, 124),
        SPECK: (136, 132, 124), MOSSY_STONE: (118, 110, 84), RUBBLE: (122, 112, 98),
        CONCRETE: (120, 120, 118), MOSS: (96, 104, 44), CRAG: (84, 82, 80), SOIL: (86, 66, 50), THATCH: (170, 140, 62), LH_BRICK: (136, 64, 42),
        BRICK_RED: (128, 86, 78), DEEP_RED: (84, 34, 30), IRON: (40, 38, 36),
        CAP: (112, 112, 104), WOOD: (78, 56, 38)}

cx_cell, floor_cell, cz_cell = nature.lighthouse_frame()
AXIS_X = (cx_cell + 0.5) * nature.VOXEL - nature.HALF
AXIS_Z = (cz_cell + 0.5) * nature.VOXEL - nature.HALF
SILL = (floor_cell + 1) * nature.VOXEL - nature.HALF

BANDS = [t * 0.1 for t in nature.LH_BANDS]          # stone, brick, stone, brick
DOOR_X0 = (nature.LH_DOOR_X - nature.LH_DOOR_HALF - 0.5) * 0.1
DOOR_X1 = (nature.LH_DOOR_X + nature.LH_DOOR_HALF + 0.5) * 0.1
DOOR_TOP = nature.LH_DOOR_TOP * 0.1
JAMB = 0.3
LINTEL_TOP = DOOR_TOP + 0.4
WIN_HALF, WIN_FRAME = 0.17, 0.11
SLAB_Y = 11.68                                      # underside of the gallery
CELL_BUDGET = 4 * 1024 * 1024                       # of one micro object's grid
GALLERY_R = 2.74


def radius(h):
    return nature.lighthouse_radius(h * 10.0) * 0.1


def point(a, r, h):
    return (AXIS_X + r * math.cos(a), SILL + h, AXIS_Z + r * math.sin(a))


def pick(rng, weights):
    return rng.choices([w[0] for w in weights], [w[1] for w in weights])[0]


# ------------------------------------------------------------------- solids --
def solid(corners, mat, faces=None):
    """Eight corners in the order bit 0 = along, bit 1 = up, bit 2 = out.
    `faces` (indices into isle_barn.FACES) limits what is drawn: a face that
    can never be seen costs triangles and load time."""
    return (corners, mat, TONE[mat], faces)


# isle_barn.FACES by what they are for a block of a ring
BACK, FRONT, UNDER, OVER, LEFT, RIGHT = range(6)
BLOCK = (FRONT, UNDER, OVER, LEFT, RIGHT)    # a block set in a wall
# the same for a box(), whose front is south (-z)
STEP = (0, 3, 4, 5)


def sector(a0, a1, h0, h1, in0, out0, mat, in1=None, out1=None, rough=0.0, rng=None, faces=None):
    """A block of a ring: angles a0..a1, heights h0..h1, radii at the foot
    (in0, out0) and at the head (in1, out1). `rough` shifts the outer corners."""
    in1 = in0 if in1 is None else in1
    out1 = out0 if out1 is None else out1
    pts = []
    for n in range(8):
        a = a1 if n & 1 else a0
        h = h1 if n & 2 else h0
        r = ((out1 if n & 2 else out0) if n & 4 else (in1 if n & 2 else in0))
        if rough and n & 4:
            r += rng.uniform(-rough, rough)
        pts.append(point(a, r, h))
    return solid(pts, mat, faces)


def box(x0, x1, y0, y1, z0, z1, mat, faces=None):
    """A box in metres from the axis (x, z) and the sill (y)."""
    pts = [(AXIS_X + (x1 if n & 1 else x0), SILL + (y1 if n & 2 else y0),
            AXIS_Z + (z1 if n & 4 else z0)) for n in range(8)]
    return solid(pts, mat, faces)


def rod(p, q, thick, mat):
    """A square bar between two points given as (x, h, z) from the axis."""
    d = [q[i] - p[i] for i in range(3)]
    n = math.sqrt(sum(v * v for v in d))
    d = [v / n for v in d]
    up = (0.0, 1.0, 0.0) if abs(d[1]) < 0.9 else (1.0, 0.0, 0.0)
    s = [d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0]]
    m = math.sqrt(sum(v * v for v in s))
    s = [v / m * thick / 2 for v in s]
    t = [s[1] * d[2] - s[2] * d[1], s[2] * d[0] - s[0] * d[2], s[0] * d[1] - s[1] * d[0]]
    pts = []
    for k in range(8):
        base = q if k & 1 else p
        c = [base[i] + (s[i] if k & 2 else -s[i]) + (t[i] if k & 4 else -t[i]) for i in range(3)]
        pts.append((AXIS_X + c[0], SILL + c[1], AXIS_Z + c[2]))
    return solid(pts, mat)


def around(a, r, h):
    return (r * math.cos(a), h, r * math.sin(a))


def ring(h0, h1, r_in, r_out, mat, n, r_in1=None, r_out1=None, a0=0.0):
    return [sector(a0 + i * math.tau / n, a0 + (i + 1) * math.tau / n, h0, h1, r_in, r_out, mat,
                   r_in1, r_out1) for i in range(n)]


# ----------------------------------------------------------------- the wall --
def openings(h):
    """(phi0, phi1, h0, h1) the masonry leaves free."""
    r = radius(h)
    out = [(math.asin((DOOR_X0 - JAMB) / r), math.asin((DOOR_X1 + JAMB) / r), -0.2, LINTEL_TOP)]
    for a, lo, hi in nature.LH_WINDOWS:
        phi = math.remainder(a + math.pi / 2, math.tau)
        half = (WIN_HALF + WIN_FRAME) / r
        out.append((phi - half, phi + half, (lo - 1) * 0.1 - WIN_FRAME, hi * 0.1 + WIN_FRAME + 0.04))
    return out


def arcs(p0, p1, h0, h1):
    """The parts of the arc p0..p1 that no opening takes at heights h0..h1."""
    parts = [(p0, p1)]
    for b0, b1, y0, y1 in openings((h0 + h1) / 2):
        if min(h1, y1) - max(h0, y0) <= 0.005:
            continue
        for shift in (-math.tau, 0.0, math.tau):
            c0, c1 = b0 + shift, b1 + shift
            nxt = []
            for s0, s1 in parts:
                if c1 <= s0 or c0 >= s1:
                    nxt.append((s0, s1))
                    continue
                if c0 > s0:
                    nxt.append((s0, c0))
                if c1 < s1:
                    nxt.append((c1, s1))
            parts = nxt
    return parts


def courses(h0, h1, height, rng, spread):
    n = max(1, int(round((h1 - h0) / height)))
    steps = [1.0 + rng.uniform(-spread, spread) for _ in range(n)]
    total, at, out = sum(steps), h0, []
    for s in steps:
        out.append((at, at + s * (h1 - h0) / total))
        at = out[-1][1]
    return out


def wall(h0, h1, rng, kind):
    """One band of masonry: mortar behind, then stones or bricks."""
    brick = kind == "brick"
    s = []
    height, length, joint = {"brick": (0.088, 0.25, 0.01), "pale": (0.19, 0.28, 0.022),
                             "grey": (0.27, 0.43, 0.034)}[kind]
    recess = 0.012 if brick else 0.045
    mortar = BRICK_RED if brick else CRAG
    for y0, y1 in courses(h0, h1, 0.3, rng, 0.0):
        cuts = sorted({y0, y1} | {v for o in openings((y0 + y1) / 2) for v in o[2:] if y0 < v < y1})
        for c0, c1 in zip(cuts, cuts[1:]):
            n = 64
            for i in range(n):
                p0 = -math.pi + i * math.tau / n
                for q0, q1 in arcs(p0, p0 + math.tau / n, c0, c1):
                    s.append(sector(q0 - math.pi / 2, q1 - math.pi / 2, c0, c1,
                                    radius(c0) - 0.12, radius(c0) - recess, mortar,
                                    radius(c1) - 0.12, radius(c1) - recess, faces=(FRONT,)))
    joints = len(s)
    for number, (y0, y1) in enumerate(courses(h0, h1, height, rng, 0.0 if brick else 0.22)):
        r = radius((y0 + y1) / 2)
        phi = rng.uniform(0.0, length) / r + (number % 2) * length / (2 * r) - math.pi
        end = phi + math.tau
        tone = rng.random()
        while phi < end - 1e-6:
            wide = length * (rng.uniform(0.92, 1.08) if brick else rng.uniform(0.6, 1.45)) / r
            nxt = min(phi + wide, end)
            if end - nxt < 0.4 * length / r:
                nxt = end
            if brick:
                mat = pick(rng, ((LH_BRICK, 84), (DEEP_RED, 8 if tone > 0.3 else 18), (BRICK_RED, 8)))
                relief, rough = rng.uniform(-0.003, 0.007), 0.002
            elif kind == "pale":
                mat = pick(rng, ((PALE, 40), (SANDY, 6), (GREY, 44), (CRAG, 10)))
                relief, rough = rng.uniform(-0.024, 0.032), 0.024
            else:
                mat = pick(rng, ((PALE, 16), (SANDY, 10), (GREY, 52), (SPECK, 6), (CRAG, 16)))
                if y0 < 0.7 and rng.random() < 0.18:
                    mat = SOIL
                relief, rough = rng.uniform(-0.02, 0.036), 0.024
            cuts = sorted({y0, y1} | {v for o in openings((y0 + y1) / 2) for v in o[2:] if y0 < v < y1})
            for c0, c1 in zip(cuts, cuts[1:]):
                top = c1 - (joint if c1 == y1 else 0.0)
                if top - c0 < 0.015:
                    continue
                for q0, q1 in arcs(phi, nxt, c0, top):
                    q0 += joint / (2 * r)
                    q1 -= joint / (2 * r)
                    if q1 - q0 < 0.03 / r:
                        continue
                    s.append(sector(q0 - math.pi / 2, q1 - math.pi / 2, c0, top,
                                    radius(c0) - 0.075, radius(c0) + relief, mat,
                                    radius(top) - 0.075, radius(top) + relief, rough, rng,
                                    (FRONT,) if brick else BLOCK))
            phi = nxt
    # a cell takes the last block written into it: on stone the mortar goes
    # last, so that the joints stay dark; a brick's joint is too fine for that
    return s if brick else s[joints:] + s[:joints]


def window(a, lo, hi, rng):
    """A slit with a stone frame, a deep reveal and an iron cross."""
    s = []
    y0, y1 = (lo - 1) * 0.1, hi * 0.1
    r = radius((y0 + y1) / 2)
    half, frame = WIN_HALF / r, WIN_FRAME / r

    def block(p0, p1, h0, h1, out, mat, depth=0.14):
        s.append(sector(a + p0, a + p1, h0, h1, radius(h0) - depth, radius(h0) + out, mat,
                        radius(h1) - depth, radius(h1) + out, 0.005, rng))

    block(-half - frame * 1.2, half + frame * 1.2, y0 - WIN_FRAME, y0, 0.075, PALE, 0.2)
    block(-half - frame * 1.1, half + frame * 1.1, y1, y1 + WIN_FRAME + 0.04, 0.055, SANDY, 0.2)
    for side in (-1, 1):
        for k, (b0, b1) in enumerate(courses(y0, y1, 0.3, rng, 0.2)):
            p = sorted((side * half, side * (half + frame * (1.0 if k % 2 else 0.8))))
            block(p[0], p[1], b0, b1 - 0.008, 0.035, PALE if k % 2 else SANDY, 0.2)
    s.append(sector(a - half - 0.07 / r, a + half + 0.07 / r, y0 - 0.06, y1 + 0.06, r - 0.18, r - 0.13, IRON))
    # iron: a mullion and two bars, a little way in
    s.append(sector(a - 0.011 / r, a + 0.011 / r, y0, y1, r - 0.13, r - 0.1, IRON))
    for k in (1, 2):
        y = y0 + k * (y1 - y0) / 3
        s.append(sector(a - half, a + half, y - 0.012, y + 0.012, r - 0.13, r - 0.1, IRON))
    return s


def door(rng):
    """Stone jambs and a lintel with a cornice round the open doorway."""
    s = []

    def front(x, h):
        return -math.sqrt(max(radius(h) ** 2 - x * x, 0.0))

    def stone(x0, x1, y0, y1, out, mat, back=0.35):
        pts = []
        for n in range(8):
            x = x1 if n & 1 else x0
            y = y1 if n & 2 else y0
            z = front((x0 + x1) / 2, y) - out if n & 4 else front((x0 + x1) / 2, y) + back
            if n & 4:
                z += rng.uniform(-0.008, 0.008)
            pts.append((AXIS_X + x, SILL + y, AXIS_Z + z))
        s.append(solid(pts, mat))

    for x0, x1 in ((DOOR_X0 - JAMB, DOOR_X0), (DOOR_X1, DOOR_X1 + JAMB)):
        for k, (y0, y1) in enumerate(courses(0.0, DOOR_TOP, 0.4, rng, 0.2)):
            inset = 0.0 if k % 2 else 0.05
            a, b = (x0 + inset, x1) if x0 < DOOR_X0 else (x0, x1 - inset)
            stone(a, b, y0, y1 - 0.012, 0.09, PALE if k % 2 else SANDY)
    stone(DOOR_X0 - JAMB - 0.04, DOOR_X1 + JAMB + 0.04, DOOR_TOP, DOOR_TOP + 0.26, 0.1, PALE)
    stone(DOOR_X0 - JAMB - 0.12, DOOR_X1 + JAMB + 0.12, DOOR_TOP + 0.26, DOOR_TOP + 0.34, 0.17, SANDY)
    stone(DOOR_X0 - JAMB - 0.07, DOOR_X1 + JAMB + 0.07, DOOR_TOP + 0.34, LINTEL_TOP, 0.13, GREY)
    # the old timber frame inside the opening
    zf = front(DOOR_X0, 1.0)
    for x0, x1 in ((DOOR_X0, DOOR_X0 + 0.07), (DOOR_X1 - 0.07, DOOR_X1)):
        s.append(box(x0, x1, 0.0, DOOR_TOP, zf + 0.12, zf + 0.22, WOOD))
    s.append(box(DOOR_X0, DOOR_X1, DOOR_TOP - 0.07, DOOR_TOP, zf + 0.12, zf + 0.22, WOOD))
    return s


# --------------------------------------------------------------- the plinth --
def plinth(ground, rng):
    s = []
    r0 = radius(0.0)

    def course(y0, y1, r_foot, r_head, length, mats, rough):
        a, end = -math.pi, math.pi
        while a < end - 1e-6:
            nxt = min(a + rng.uniform(0.7, 1.3) * length / r_foot, end)
            if end - nxt < 0.4 * length / r_foot:
                nxt = end
            gap = 0.012 / r_foot
            relief = rng.uniform(-0.025, 0.025)
            s.append(sector(a + gap, nxt - gap, y0, y1 - 0.02, r_foot - 0.3, r_foot + relief,
                            pick(rng, mats), r_head - 0.3, r_head + relief, rough, rng, BLOCK))
            a = nxt
        s.extend(sector(i * math.tau / 56, (i + 1) * math.tau / 56, y0, y1, r_foot - 0.32,
                        r_foot - 0.06, CRAG, r_head - 0.32, r_head - 0.06, faces=(FRONT,))
                 for i in range(56))

    big = ((GREY, 50), (PALE, 25), (SANDY, 13), (CRAG, 12))
    course(-0.9, -0.45, r0 + 0.34, r0 + 0.3, 0.75, big, 0.02)
    course(-0.45, -0.1, r0 + 0.18, r0 + 0.11, 0.65, big, 0.02)
    course(-0.1, 0.03, r0 + 0.23, r0 + 0.19, 0.9, ((PALE, 50), (GREY, 30), (SANDY, 20)), 0.008)
    # rough footing from the plinth down into the knoll
    n = 44
    for i in range(n):
        a = -math.pi + i * math.tau / n
        low = min(ground(*point(a + k * math.tau / n, r0 + 0.3, 0)[0::2]) for k in (0, 1)) - SILL - 0.3
        y = -0.9
        while y > low:
            y0 = max(low, y - rng.uniform(0.25, 0.45))
            s.append(sector(a + 0.004, a + math.tau / n - 0.004, y0, y - 0.015, r0 - 0.05,
                            r0 + 0.3 + rng.uniform(-0.05, 0.1), pick(rng, big), rough=0.04, rng=rng,
                            faces=BLOCK))
            y = y0
    return s


def stairs(ground, rng):
    s = []
    treads = ((GREY, 66), (PALE, 22), (SANDY, 12))
    risers = ((GREY, 55), (CRAG, 30), (SOIL, 15))
    half = nature.LH_STAIR_HALF * 0.1 + 0.04
    for step, (top, near, far, mid) in enumerate(nature.lighthouse_steps()):
        y = top * 0.1
        z0, z1 = -far * 0.1 - 0.09, -near * 0.1 + 0.02
        x = mid * 0.1 - half + rng.uniform(-0.06, 0.03)
        end = mid * 0.1 + half + rng.uniform(-0.03, 0.06)
        while x < end - 0.01:
            nxt = min(end, x + rng.uniform(0.4, 0.95))
            if end - nxt < 0.25:
                nxt = end
            lift = rng.uniform(-0.012, 0.012)
            nose = rng.uniform(-0.025, 0.025)
            s.append(box(x + 0.008, nxt - 0.008, y - 0.065, y + lift, z0 + nose - 0.05, z1,
                         pick(rng, treads), STEP))
            # a dark gap under the lip, then the riser
            s.append(box(x + 0.012, nxt - 0.012, y - 0.115, y - 0.065, z0 + nose + 0.035, z1,
                         SOIL, STEP))
            s.append(box(x + 0.012, nxt - 0.012, y - 0.31, y - 0.115, z0 + nose + 0.01, z1,
                         pick(rng, risers), STEP))
            x = nxt
        # the flanks down into the ground
        for side in (-1, 1):
            edge = mid * 0.1 + side * (half - 0.07)
            low = ground(AXIS_X + edge, AXIS_Z + (z0 + z1) / 2) - SILL - 0.25
            h = y - 0.3
            while h > low:
                h0 = max(low, h - rng.uniform(0.2, 0.35))
                out = rng.uniform(0.0, 0.07)
                s.append(box(edge - 0.1 - (out if side < 0 else 0), edge + 0.1 + (out if side > 0 else 0),
                             h0, h - 0.012, z0 + 0.05, z1, pick(rng, risers), STEP))
                h = h0
    return s


def lichen(rng):
    """Yellow-green flecks on the plinth and the lowest courses."""
    s = []
    r0 = radius(0.0)
    for _ in range(900):
        a = rng.uniform(-math.pi, math.pi)
        x = math.cos(a)
        h = rng.choice((0.03, rng.uniform(-0.7, -0.05), rng.uniform(0.05, 0.5) ** 1.5))
        if h > 0.03:
            r = radius(h) + 0.032
        elif h > -0.1:
            r, h = r0 + rng.uniform(0.02, 0.2), 0.035
        else:
            r = r0 + (0.36 if h < -0.45 else 0.19)
        if math.sin(a) < 0 and DOOR_X0 - 0.9 < r * x < DOOR_X1 + 0.5 and h < 0.1:
            continue                        # the stair
        wide, high = rng.uniform(0.05, 0.17) / r, rng.uniform(0.02, 0.07)
        mat = pick(rng, ((THATCH, 62), (MOSS, 38)))
        if h == 0.035:
            s.append(sector(a, a + wide, h - 0.01, h, r, r + high * 2, mat, faces=(OVER,)))
        else:
            s.append(sector(a, a + wide, h, h + high, r - 0.02, r, mat, faces=(FRONT,)))
    return s


# -------------------------------------------------------------- the gallery --
def gallery(rng):
    s = []
    n = 22
    # stepped corbels under the slab
    for i in range(n):
        a = -math.pi / 2 + (i + 0.5) * math.tau / n
        for y0, y1, out, wide in ((10.94, 11.18, 2.22, 0.16), (11.18, 11.43, 2.43, 0.18),
                                  (11.43, SLAB_Y, 2.64, 0.2)):
            r = radius(y0)
            half = wide / (2 * out)
            s.append(sector(a - half, a + half, y0, y1, r - 0.1, out - 0.09, SANDY,
                            r - 0.1, out, 0.006, rng))
    s += ring(SLAB_Y, 11.83, 1.9, GALLERY_R - 0.1, SANDY, 48, 1.9, GALLERY_R - 0.06)
    for i in range(36):
        a = i * math.tau / 36
        s.append(sector(a + 0.003, a + math.tau / 36 - 0.003, 11.83, 12.02, 1.62, GALLERY_R,
                        SANDY if i % 3 else GREY, rough=0.006, rng=rng))
    # the iron railing
    r = GALLERY_R - 0.12
    posts = 24
    for i in range(posts):
        a = -math.pi / 2 + (i + 0.5) * math.tau / posts
        s.append(rod(around(a, r, 12.0), around(a, r, 13.2), 0.05, IRON))
        s.append(rod(around(a, r, 13.2), around(a, r, 13.27), 0.075, IRON))
        for k in (1, 2, 3):
            b = a + k * math.tau / (4 * posts)
            s.append(rod(around(b, r, 12.02), around(b, r, 13.16), 0.024, IRON))
    for y, thick in ((13.16, 0.055), (12.9, 0.025), (12.12, 0.03)):
        m = posts * 4
        for i in range(m):
            a = -math.pi / 2 + i * math.tau / m
            s.append(rod(around(a, r, y), around(a + math.tau / m, r, y), thick, IRON))
    return s


def lantern():
    """A twelve-sided glazed lantern under a low metal cap with a ventilator
    and a weather rod. The panes are open, so that the lamp shines out."""
    s = []
    n, r = 12, 1.62
    a0 = -math.pi / 2 - math.pi / 12
    corner = [a0 + i * math.tau / n for i in range(n)]
    for i in range(n):
        a, b = corner[i], corner[i] + math.tau / n
        s.append(sector(a, b, 12.0, 12.12, r - 0.06, r + 0.08, GREY))
        s.append(sector(a, b, 12.12, 12.9, r - 0.05, r, CAP))
        s.append(sector(a, b, 12.9, 13.0, r - 0.06, r + 0.06, IRON))
        for t in (0.1, 0.9):                                   # raised panel edges
            m = a + (b - a) * t
            s.append(rod(around(m, r + 0.01, 12.2), around(m, r + 0.01, 12.82), 0.035, IRON))
        s.append(rod(around(a, r, 12.0), around(a, r, 15.45), 0.095, CAP))
        s.append(rod(around((a + b) / 2, r * math.cos(math.pi / n), 13.0),
                     around((a + b) / 2, r * math.cos(math.pi / n), 15.45), 0.034, CAP))
        for y, thick in ((13.5, 0.03), (14.7, 0.045)):
            s.append(rod(around(a, r, y), around(b, r, y), thick, CAP))
    s += ring(15.4, 15.56, r - 0.1, r + 0.08, CAP, n, a0=a0)
    s += ring(15.56, 15.66, r - 0.2, r + 0.22, SANDY, n, a0=a0)
    profile = ((15.66, 1.84), (15.92, 1.73), (16.17, 1.5), (16.4, 1.15), (16.6, 0.72), (16.74, 0.34))
    for (y0, r0), (y1, r1) in zip(profile, profile[1:]):
        s += ring(y0, y1, max(0.0, r0 - 0.14), r0, CAP, n, max(0.0, r1 - 0.14), r1, a0=a0)
    for i in range(n):                                          # ribs down the cap
        for (y0, r0), (y1, r1) in zip(profile, profile[1:]):
            s.append(rod(around(corner[i], r0 + 0.01, y0), around(corner[i], r1 + 0.01, y1), 0.045, IRON))
        s.append(rod(around(corner[i], r + 0.2, 15.62), around(corner[i], r + 0.24, 15.84), 0.035, IRON))
    s += ring(16.72, 16.8, 0.0, 0.46, IRON, n)
    s += ring(16.8, 17.04, 0.0, 0.27, CAP, n)
    s += ring(17.04, 17.1, 0.0, 0.36, IRON, n)
    for y0, y1, r0, r1 in ((17.1, 17.2, 0.16, 0.27), (17.2, 17.32, 0.27, 0.27), (17.32, 17.42, 0.27, 0.12)):
        s += ring(y0, y1, 0.0, r0, CAP, n, 0.0, r1)
    s.append(rod((0.0, 17.4, 0.0), (0.0, 18.75, 0.0), 0.05, IRON))
    s.append(rod((-0.34, 17.95, 0.0), (0.34, 17.95, 0.0), 0.032, IRON))
    s.append(rod((0.0, 18.2, -0.26), (0.0, 18.2, 0.26), 0.028, IRON))
    for x in (-0.34, 0.34):
        s.append(rod((x, 17.95, 0.0), (x, 18.13, 0.0), 0.04, IRON))
    return s


# -------------------------------------------------------------------- brick --
def brick_picture(size=512):
    """Old fired clay without joints (the joints are the mesh's): mottled red,
    sooty patches and a few flecks of lime. Repeats without a seam."""
    rng = np.random.default_rng(1873)
    fx, fy = np.meshgrid(np.fft.fftfreq(size) * size, np.fft.fftfreq(size) * size)

    def noise(coarse, fine):
        band = np.exp(-((np.hypot(fx, fy) - coarse) / fine) ** 2)
        out = np.fft.ifft2(np.fft.fft2(rng.standard_normal((size, size))) * band).real
        return out / out.std()

    broad, middle, grain = noise(4, 3), noise(18, 10), noise(120, 60)
    picture = np.array((134.0, 60.0, 38.0)) * (1 + 0.1 * broad + 0.09 * middle + 0.13 * grain)[..., None]
    orange = np.clip(noise(9, 4) - 0.9, 0, 1)[..., None]
    picture += orange * np.array((38.0, 22.0, 4.0))
    soot = np.clip(noise(14, 8) - 1.1, 0, 1)[..., None]
    picture *= 1 - 0.45 * soot
    lime = np.clip(noise(60, 25) - 2.1, 0, 1)[..., None]
    picture = picture * (1 - lime) + np.array((198.0, 180.0, 158.0)) * lime
    return Image.fromarray(np.clip(picture, 0, 255).astype(np.uint8), "RGB")


def bind_brick(scenery):
    """The brick's picture and its slot; the path leaves that slot first."""
    path_cells = to_cells(read_layer(os.path.join(scenery, "path_lighthouse_barn.vxw")))
    moved = [k for k, c in path_cells.items() if c[6] == LH_BRICK]
    if moved:
        for k in moved:
            path_cells[k][6] = PLAIN_GRAVEL
        write_layer(scenery, "path_lighthouse_barn", path_cells)
    brick_picture().save(os.path.join(scenery, BRICK_TEXTURE))
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    entry = next(e for e in json.loads(text)["textures"] if e["mat"] == LH_BRICK)
    if entry["file"] == BRICK_TEXTURE:
        return
    pattern = r'\{[^{}]*"mat":\s*%d\b[^{}]*\}' % LH_BRICK
    new = json.dumps({"file": BRICK_TEXTURE, "mat": LH_BRICK, "scale": BRICK_SCALE})
    text, count = re.subn(pattern, new, text)
    if count != 1:
        raise SystemExit("could not bind the brick in " + path)
    with open(path + ".tmp", "w", encoding="utf-8") as fh:
        fh.write(text)
    os.replace(path + ".tmp", path)


# ------------------------------------------------------------------ writing --
def write_micro(scenery, name, solids, voxel):
    """micro/NAME.vxw and NAME.stl of solids in world metres; its world.json
    entry. "baked": lit from values worked out per corner at load."""
    origin = tuple(min(s[0][n][a] for s in solids for n in range(8)) + 0.0015 for a in range(3))
    span = [max(s[0][n][a] for s in solids for n in range(8)) - origin[a] for a in range(3)]
    while math.prod(int(v / voxel) + 10 for v in span) > CELL_BUDGET:
        voxel = round(voxel * 1.04, 4)
    cells = voxelise([s[:3] for s in solids], origin, voxel)
    cells.setdefault((0, 0, 0), (solids[0][1], solids[0][2]))
    with tempfile.NamedTemporaryFile("w", suffix=".cells", delete=False) as fh:
        for (i, j, k), (mat, rgb) in sorted(cells.items()):
            shade = jitter((i, j, k))
            fh.write("%d %d %d %d %d %d %d\n" % (i, j, k, mat, *(max(0, min(255, c + shade)) for c in rgb)))
        path = fh.name
    p = subprocess.run([os.path.join(ROOT, "build", "vf_microvox"), "--cells", path,
                        "--voxel", str(voxel), "--out", name], capture_output=True, text=True,
                       cwd=ROOT, env=dict(os.environ, VF_SCENERY=scenery))
    os.unlink(path)
    if p.returncode:
        raise SystemExit("micro %s failed:\n%s" % (name, (p.stdout + p.stderr)[-1500:]))
    tris = []
    for pts, _, _, faces in solids:
        six = mesh_triangles(pts)
        tris += [t for f in (range(6) if faces is None else faces) for t in six[2 * f:2 * f + 2]]
    with open(os.path.join(scenery, "micro", name + ".stl"), "wb") as fh:
        fh.write(b"\0" * 80 + struct.pack("<I", len(tris)))
        for a, b, c in tris:
            fh.write(struct.pack("<12fH", 0, 0, 0, *a, *b, *c, 0))
    size = [max(k[a] for k in cells) + 1 for a in range(3)]
    print("micro %-20s %8d cells of %.3f m  %s  %6d triangles"
          % (name, len(cells), voxel, size, len(tris)))
    return {"file": "micro/%s.vxw" % name, "role": "micro", "name": name,
            "pos": [round(v, 4) for v in origin], "rot": 0.0, "rotX": 0.0, "rotZ": 0.0,
            "enabled": True, "behaviour": "baked", "meshSource": "micro/%s.stl" % name, "meshUp": "y"}


def build(scenery):
    ground = ground_heights(scenery, AXIS_X - 8.4, AXIS_X + 8.4, AXIS_Z - 12.0, AXIS_Z + 8.4, 0.4)
    rng = random.Random(1873)
    parts = {}
    parts["isle_lh_plinth"] = (plinth(ground, rng), 0.055)
    parts["isle_lh_stone1"] = (wall(0.03, BANDS[0], rng, "grey") + door(rng), 0.045)
    parts["isle_lh_brick1"] = (wall(BANDS[0], BANDS[1], rng, "brick"), 0.04)
    parts["isle_lh_stone2"] = (wall(BANDS[1], BANDS[2], rng, "pale"), 0.045)
    parts["isle_lh_brick2"] = (wall(BANDS[2], SLAB_Y, rng, "brick"), 0.04)
    # each window goes with the band that holds its middle
    for a, lo, hi in nature.LH_WINDOWS:
        mid = (lo + hi) * 0.05
        name = ("isle_lh_stone1", "isle_lh_brick1", "isle_lh_stone2", "isle_lh_brick2")[
            sum(mid >= b for b in BANDS[:3])]
        parts[name][0].extend(window(a, lo, hi, rng))
    parts["isle_lh_stairs"] = (stairs(ground, rng), 0.045)
    parts["isle_lh_plinth"][0].extend(lichen(rng))
    parts["isle_lh_gallery"] = (gallery(rng), 0.035)
    parts["isle_lh_lantern"] = (lantern(), 0.035)
    return [write_micro(scenery, name, solids, voxel) for name, (solids, voxel) in parts.items()]


# layers an earlier version of this tool made: grass is never voxel geometry on
# this island
RETIRED = ("isle_lh_tufts",)


def manifest(scenery, micro):
    """Add or replace this tool's layers, a line each, and leave the rest of
    the file as it is written."""
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    names = {e["name"] for e in micro}
    # the lines an earlier run added
    files = "|".join(re.escape(f) for f in
                     [e["file"] for e in micro] + ["micro/%s.vxw" % n for n in RETIRED])
    new = re.sub(r',\n    \{"file": "(?:%s)"[^\n]*\}' % files, "", text)
    if any(e["name"] in names for e in json.loads(new)["layers"]):
        # re-laid out since (by the app or by hand): write the whole file anew
        man = json.loads(new)
        man["layers"] = [e for e in man["layers"] if e["name"] not in names]
        new = json.dumps(man, indent=1)
    # just after the last layer: find the bracket that closes the list
    at = new.index("[", new.index('"layers"'))
    _, length = json.JSONDecoder().raw_decode(new[at:])
    end = len(new[:at + length - 1].rstrip())
    new = new[:end] + "".join(",\n    " + json.dumps(e) for e in micro) + new[end:]
    if json.loads(new)["layers"][-len(micro):] != micro:
        raise SystemExit("could not add the layers to " + path)
    if new != text:
        with open(path + ".tmp", "w", encoding="utf-8") as fh:
            fh.write(new)
        os.replace(path + ".tmp", path)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    scenery = os.path.abspath(ap.parse_args().scenery)
    bind_brick(scenery)
    manifest(scenery, build(scenery))


if __name__ == "__main__":
    main()
