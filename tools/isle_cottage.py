#!/usr/bin/env python3
"""The half-timbered cottage on LighthouseIsle, after the reference picture.

Rebuilds the layers isle_house (walls, roof, chimney) and isle_interiors
(stone foot, floor, furniture) square to the lattice, and writes the fine parts
(timber frame, windows, door, porch, lantern, bench, flowers, fences) as micro
objects named isle_cottage_*. Run after tools/isle_barn.py:

    python3 tools/isle_cottage.py [--scenery DIR]

Everything is in world metres. The cassette (-15.8, 2.38, -7.6) and the lamp
house_lamp (-18.1, 4.0, -6.0) of game.json stay where they are.
"""
import argparse
import json
import math
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
import isle_barn as barn  # noqa: E402  micro writer and box primitives
from isle_buildings import ROOT, index, read_layer, to_cells, write_layer, world  # noqa: E402

X0, X1 = -18.7, -14.3          # outer faces of the side walls
Z0, Z1 = -9.0, -3.2            # outer faces of the front (door) and back gable
XC = (X0 + X1) / 2
FLOOR = 2.2
EAVE = 4.8
PITCH = 1.2                    # rise over run
RIDGE = EAVE + (XC - X0) * PITCH
WALL = 0.2

TILE, PLASTER, TIMBER, STONE, BOARDS = 36, 37, 38, 39, 42
WALNUT, WHITE, GREEN, BRASS, TRIM, RED, IRON = 6, 16, 18, 26, 43, 44, 45
TONE = {TILE: (150, 74, 52), PLASTER: (214, 204, 182), STONE: (118, 110, 86),
        BOARDS: (128, 96, 62), 4: (132, 124, 110)}  # 4: gravel

# openings: (wall, centre along it, half width, sill, head)
WINDOWS = (("front", -15.4, 0.5, 3.05, 4.15), ("front", XC, 0.35, 5.15, 5.95),
           ("back", XC, 0.55, 3.05, 4.15),
           ("west", -7.4, 0.45, 3.05, 4.15), ("west", -4.7, 0.45, 3.05, 4.15),
           ("east", -7.4, 0.45, 3.05, 4.15), ("east", -4.7, 0.45, 3.05, 4.15))
DOOR = (-17.6, -16.6, 4.25)    # x from, x to, head


def cells_of(x0, x1, y0, y1, z0, z1):
    for i in range(index(x0 + 0.001), index(x1 - 0.001) + 1):
        for j in range(index(y0 + 0.001), index(y1 - 0.001) + 1):
            for k in range(index(z0 + 0.001), index(z1 - 0.001) + 1):
                yield (i, j, k)


def fill(cells, x0, x1, y0, y1, z0, z1, mat):
    for k in cells_of(x0, x1, y0, y1, z0, z1):
        if mat is None:
            cells.pop(k, None)
            continue
        j = ((k[0] * 7 + k[1] * 13 + k[2] * 5) % 9) - 4
        cells[k] = [mat] + [max(0, min(255, c + j)) for c in TONE[mat]] + [0, 240, 0]


def wall_box(side, a0, a1, y0, y1, d0, d1):
    """A box on a wall: `a` runs along it, d from its outer face, outwards."""
    if side == "front":
        return (a0, a1, y0, y1, Z0 - d1, Z0 - d0)
    if side == "back":
        return (a0, a1, y0, y1, Z1 + d0, Z1 + d1)
    if side == "west":                       # the -x wall
        return (X0 - d1, X0 - d0, y0, y1, a0, a1)
    return (X1 + d0, X1 + d1, y0, y1, a0, a1)


def house():
    c = {}
    fill(c, X0, X1, FLOOR, EAVE, Z0, Z0 + WALL, PLASTER)
    fill(c, X0, X1, FLOOR, EAVE, Z1 - WALL, Z1, PLASTER)
    fill(c, X0, X0 + WALL, FLOOR, EAVE, Z0, Z1, PLASTER)
    fill(c, X1 - WALL, X1, FLOOR, EAVE, Z0, Z1, PLASTER)
    y = EAVE
    while y < RIDGE - 0.15:                  # the gable triangles
        half = (RIDGE - y - 0.1) / PITCH
        for z in (Z0, Z1 - WALL):
            fill(c, XC - half, XC + half, y, y + 0.1, z, z + WALL, PLASTER)
        y += 0.1
    over, verge = 0.45, 0.35                 # the roof: two cells thick
    n = int((XC - X0 + over) / 0.1) + 1
    for s in range(n):
        d = s * 0.1                          # distance from the ridge
        top = RIDGE + 0.2 - d * PITCH
        for sgn in (-1, 1):
            a, b = sorted((XC + sgn * d, XC + sgn * (d + 0.1)))
            fill(c, a, b, top - 0.25, top, Z0 - verge, Z1 + verge, TILE)
    fill(c, XC - 0.2, XC + 0.2, RIDGE + 0.1, RIDGE + 0.35, Z0 - verge, Z1 + verge, TILE)
    # chimney through the east slope
    fill(c, X1 - 1.4, X1 - 0.7, EAVE, RIDGE + 1.2, -7.6, -6.9, STONE)
    fill(c, X1 - 1.5, X1 - 0.6, RIDGE + 1.2, RIDGE + 1.4, -7.7, -6.8, STONE)
    fill(c, X1 - 1.2, X1 - 0.9, RIDGE + 0.9, RIDGE + 1.4, -7.4, -7.1, None)
    for side, at, half, sill, head in WINDOWS:
        fill(c, *wall_box(side, at - half, at + half, sill, head, -WALL, 0.0), None)
    fill(c, DOOR[0], DOOR[1], FLOOR, DOOR[2], Z0, Z0 + WALL, None)
    return c


def foundation(ground):
    """Stone foot down into the ground, floor, steps, path and furniture."""
    c = {}
    tx0, tx1, tz0, tz1 = X0 - 0.4, X1 + 0.4, Z0 - 0.9, Z1 + 0.4
    for i in range(index(tx0), index(tx1)):
        for k in range(index(tz0), index(tz1)):
            x, z = world(i) + 0.05, world(k) + 0.05
            edge = (i in (index(tx0), index(tx1) - 1)) or (k in (index(tz0), index(tz1) - 1))
            low = ground(x, z) - 0.4 if edge else FLOOR - 0.2
            inside = X0 < x < X1 and Z0 < z < Z1
            top = FLOOR - 0.1 if inside else FLOOR
            for j in range(index(low), index(top + 0.001)):
                fill(c, x - 0.05, x + 0.05, world(j), world(j) + 0.1, z - 0.05, z + 0.05, STONE)
    fill(c, X0 + WALL, X1 - WALL, FLOOR - 0.1, FLOOR, Z0 + WALL, Z1 - WALL, BOARDS)
    fill(c, DOOR[0], DOOR[1], FLOOR - 0.1, FLOOR, Z0, Z0 + WALL, STONE)
    mid = (DOOR[0] + DOOR[1]) / 2
    z, top, step = tz0, FLOOR - 0.2, 0
    while step < 12 and top > ground(mid, z - 0.15) + 0.03:
        fill(c, mid - 0.8, mid + 0.8, ground(mid, z - 0.15) - 0.4, top, z - 0.3, z, STONE)
        z, top, step = z - 0.3, top - 0.2, step + 1
    rng = random.Random(7)
    for n in range(40):                      # a cobbled path away from the steps
        for a in range(-7, 8):
            x, pz = mid + a * 0.1 + 0.05, z - n * 0.1 - 0.05
            j = index(ground(x, pz)) - 1
            fill(c, x - 0.05, x + 0.05, world(j), world(j) + 0.1, pz - 0.05, pz + 0.05,
                 STONE if rng.random() < 0.6 else 4)
    return c, z


# ---------------------------------------------------------------- fine objects --
def wb(x0, x1, y0, y1, z0, z1, mat, rgb=None):
    """A box in world metres for barn.write_micro, which takes barn axes."""
    return barn.box(barn.ORIGIN_X - x1, barn.ORIGIN_X - x0, y0 - barn.FLOOR_Y,
                    y1 - barn.FLOOR_Y, z0 - barn.ORIGIN_Z, z1 - barn.ORIGIN_Z, mat, rgb)


def on(side, a0, a1, y0, y1, d0, d1, mat):
    return wb(*wall_box(side, a0, a1, y0, y1, d0, d1), mat)


def brace(side, a0, y0, a1, y1, w, d0, d1, mat=TIMBER):
    n = max(2, int(math.hypot(a1 - a0, y1 - y0) / 0.04))
    out = []
    for s in range(n):
        t = (s + 0.5) / n
        a, y = a0 + (a1 - a0) * t, y0 + (y1 - y0) * t
        out.append(on(side, a - w / 2, a + w / 2, y - w / 2, y + w / 2, d0, d1, mat))
    return out


def cuts(side, y0, y1):
    """The openings on this wall that a rail from y0 to y1 would cross."""
    holes = [(at - half - 0.08, at + half + 0.08) for s, at, half, lo, hi in WINDOWS
             if s == side and lo < y1 and hi > y0]
    if side == "front" and y0 < DOOR[2]:
        holes.append((DOOR[0] - 0.15, DOOR[1] + 0.15))
    return sorted(holes)


def rail(side, a0, a1, y0, y1):
    s, at = [], a0
    for lo, hi in cuts(side, y0, y1) + [(a1, a1)]:
        if lo > at + 0.02:
            s.append(on(side, at, min(lo, a1), y0, y1, 0.0, 0.05, TIMBER))
        at = max(at, hi)
    return s


def frame():
    s = []
    for side, a0, a1 in (("front", X0, X1), ("back", X0, X1), ("west", Z0, Z1), ("east", Z0, Z1)):
        for y in (FLOOR, 2.92, EAVE - 0.16):
            s += rail(side, a0, a1, y, y + 0.14)
        posts = [a0 + 0.08, a1 - 0.08]
        for sd, at, half, lo, hi in WINDOWS:
            if sd == side and lo < EAVE:
                posts += [at - half - 0.15, at + half + 0.15]
        if side == "front":
            posts += [DOOR[0] - 0.22, DOOR[1] + 0.22]
        for p in posts:
            s.append(on(side, p - 0.07, p + 0.07, FLOOR, EAVE, 0.0, 0.055, TIMBER))
        for p, q in ((a0 + 0.12, a0 + 0.85), (a1 - 0.12, a1 - 0.85)):
            if not any(min(p, q) < hi and max(p, q) > lo for lo, hi in cuts(side, 3.0, EAVE)):
                s += brace(side, p, 3.05, q, EAVE - 0.2, 0.11, 0.0, 0.045)
    for side in ("front", "back"):           # gables: tie beam, collar, rafters
        s.append(on(side, X0, X1, EAVE, EAVE + 0.16, 0.0, 0.06, TIMBER))
        half = (RIDGE - 6.1) / PITCH
        s.append(on(side, XC - half, XC + half, 6.05, 6.19, 0.0, 0.05, TIMBER))
        for sgn in (-1, 1):
            s += brace(side, XC + sgn * (XC - X0), EAVE, XC, RIDGE - 0.05, 0.16, 0.0, 0.07)
            p = XC + sgn * 0.55
            s.append(on(side, p - 0.06, p + 0.06, EAVE, 6.1, 0.0, 0.045, TIMBER))
            s += brace(side, XC + sgn * 1.6, EAVE + 0.15, XC + sgn * 0.6, 5.75, 0.1, 0.0, 0.04)
        s.append(on(side, XC - 0.06, XC + 0.06, 6.15, RIDGE - 0.1, 0.0, 0.045, TIMBER))
    return s


def roof_trim():
    """Barge boards, ridge tiles, eaves gutters."""
    s = []
    for z in (Z0 - 0.4, Z1 + 0.35):
        for sgn in (-1, 1):
            n = 60
            for i in range(n):
                d = (XC - X0 + 0.5) * (i + 0.5) / n
                x, y = XC + sgn * d, RIDGE + 0.2 - d * PITCH
                s.append(wb(x - 0.045, x + 0.045, y - 0.27, y - 0.09, z, z + 0.05, TIMBER))
    z = Z0 - 0.37
    while z < Z1 + 0.33:
        s.append(wb(XC - 0.13, XC + 0.13, RIDGE + 0.35, RIDGE + 0.42, z, z + 0.27, TILE))
        s.append(wb(XC - 0.08, XC + 0.08, RIDGE + 0.42, RIDGE + 0.46, z + 0.01, z + 0.26, TILE))
        z += 0.29
    y = RIDGE + 0.2 - (XC - X0 + 0.5) * PITCH
    for x in (X0 - 0.56, X1 + 0.48):
        s.append(wb(x, x + 0.08, y - 0.08, y, Z0 - 0.35, Z1 + 0.35, IRON))
    return s


def windows():
    s = []
    for side, at, half, sill, head in WINDOWS:
        a0, a1 = at - half, at + half
        for x0, x1, y0, y1 in ((a0 - 0.08, a0, sill, head), (a1, a1 + 0.08, sill, head),
                               (a0 - 0.1, a1 + 0.1, head, head + 0.1),
                               (a0 - 0.1, a1 + 0.1, sill - 0.08, sill)):
            s.append(on(side, x0, x1, y0, y1, -0.02, 0.07, TIMBER))
        for x in (at - 0.02, at - half / 2 - 0.012, at + half / 2 - 0.012):
            s.append(on(side, x, x + 0.03, sill, head, -0.1, -0.07, TRIM))
        s.append(on(side, a0, a1, (sill + head) / 2 - 0.015, (sill + head) / 2 + 0.015,
                    -0.1, -0.07, TRIM))
        if head < EAVE:                      # shutters, Z braced, and a flower box
            for p, q in ((a0 - 0.1 - half * 0.8, a0 - 0.1), (a1 + 0.1, a1 + 0.1 + half * 0.8)):
                s.append(on(side, p, q, sill, head, 0.055, 0.09, WALNUT))
                for y in (sill + 0.12, head - 0.18):
                    s.append(on(side, p + 0.02, q - 0.02, y, y + 0.07, 0.09, 0.11, TIMBER))
                s += brace(side, p + 0.05, sill + 0.19, q - 0.05, head - 0.18, 0.05, 0.09, 0.105)
    return s


def flowers(rng, side, a0, a1, y, d0, d1, bloom, count=90):
    s = []
    for _ in range(count):
        a, d = rng.uniform(a0, a1), rng.uniform(d0, d1)
        h = rng.uniform(0.02, 0.17)
        s.append(on(side, a - 0.035, a + 0.035, y, y + h, d - 0.03, d + 0.03, GREEN))
        if rng.random() < 0.45:
            s.append(on(side, a - 0.03, a + 0.03, y + h, y + h + 0.05, d - 0.03, d + 0.03, bloom))
    return s


def flower_boxes():
    rng, s = random.Random(11), []
    for side, at, half, sill, head in WINDOWS:
        if head < EAVE:
            s.append(on(side, at - half, at + half, sill - 0.27, sill - 0.09, 0.05, 0.24, WALNUT))
            s += flowers(rng, side, at - half, at + half, sill - 0.1, 0.08, 0.22, RED, 40)
    return s


def door():
    """Plank leaf with iron straps and ring; hinged at its -x edge."""
    x0, x1, head = DOOR
    s, w = [], (x1 - x0) / 4
    for n in range(4):
        s.append(wb(x0 + n * w, x0 + (n + 1) * w - 0.012, FLOOR + 0.02, head - 0.02,
                    Z0 - 0.02, Z0 + 0.1, WALNUT))
        s.append(wb(x0 + (n + 1) * w - 0.012, x0 + (n + 1) * w, FLOOR + 0.02, head - 0.02,
                    Z0 + 0.01, Z0 + 0.07, TIMBER))
    for y in (FLOOR + 0.35, head - 0.45):
        s.append(wb(x0 + 0.03, x0 + 0.75, y, y + 0.07, Z0 - 0.04, Z0 - 0.02, IRON))
    for a, y, wid, hig in ((x1 - 0.2, 3.25, 0.12, 0.025), (x1 - 0.2, 3.1, 0.12, 0.025),
                           (x1 - 0.2, 3.1, 0.025, 0.17), (x1 - 0.105, 3.1, 0.025, 0.17)):
        s.append(wb(a, a + wid, y, y + hig, Z0 - 0.045, Z0 - 0.02, IRON))
    return s


def porch():
    """Stone surround, timber hood on brackets, hanging lantern."""
    x0, x1, head = DOOR
    rng, s = random.Random(5), []
    y = FLOOR
    while y < head:
        h = rng.uniform(0.2, 0.34)
        for a, b in ((x0 - rng.uniform(0.14, 0.22), x0), (x1, x1 + rng.uniform(0.14, 0.22))):
            s.append(wb(a, b, y, min(y + h - 0.015, head), Z0 - 0.08, Z0, STONE))
        y += h
    s.append(wb(x0 - 0.22, x1 + 0.22, head, head + 0.18, Z0 - 0.1, Z0, STONE))
    for i in range(8):                       # the hood
        d = i * 0.09
        s.append(wb(x0 - 0.35, x1 + 0.35, head + 0.5 - i * 0.035, head + 0.56 - i * 0.035,
                    Z0 - d - 0.1, Z0 - d, TILE))
    for x in (x0 - 0.3, x1 + 0.2):
        s.append(wb(x, x + 0.1, head + 0.2, head + 0.3, Z0 - 0.7, Z0, TIMBER))
        s.append(wb(x, x + 0.1, head - 0.25, head + 0.3, Z0 - 0.09, Z0, TIMBER))
        s += brace("front", x + 0.05, head - 0.2, x + 0.05, head - 0.2, 0.1, 0.0, 0.1)
        for t in range(12):
            d = 0.08 + t * 0.045
            s.append(wb(x + 0.01, x + 0.09, head - 0.22 + t * 0.038, head - 0.14 + t * 0.038,
                        Z0 - d - 0.05, Z0 - d, TIMBER))
    lx, lz = x1 + 0.52, Z0 - 0.3             # the lantern beside the door
    s.append(wb(lx - 0.015, lx + 0.015, 3.98, 4.02, lz, Z0, IRON))
    s.append(wb(lx - 0.012, lx + 0.012, 3.88, 3.98, lz - 0.012, lz + 0.012, IRON))
    for a, b in ((-0.1, -0.075), (0.075, 0.1)):
        for c, d in ((-0.1, -0.075), (0.075, 0.1)):
            s.append(wb(lx + a, lx + b, 3.52, 3.82, lz + c, lz + d, IRON))
    for y0, y1, h in ((3.48, 3.52, 0.12), (3.82, 3.85, 0.14), (3.85, 3.88, 0.07)):
        s.append(wb(lx - h, lx + h, y0, y1, lz - h, lz + h, IRON))
    s.append(wb(lx - 0.04, lx + 0.04, 3.55, 3.72, lz - 0.04, lz + 0.04, barn.FLAME))
    return s


def garden(ground):
    """Bench by the front wall, pot, beds, vines, fences."""
    rng, s = random.Random(19), []
    bx0, bx1 = -15.9, -14.5                  # bench under the front window
    for d in (0.16, 0.27, 0.38):
        s.append(wb(bx0, bx1, 2.62, 2.67, Z0 - d - 0.09, Z0 - d, WALNUT))
    for x in (bx0 + 0.05, bx1 - 0.12):
        for z in (Z0 - 0.45, Z0 - 0.2):
            s.append(wb(x, x + 0.07, FLOOR, 2.62, z, z + 0.07, TIMBER))
        s.append(wb(x, x + 0.07, 2.62, 3.0, Z0 - 0.14, Z0 - 0.09, TIMBER))
    s.append(wb(bx0, bx1, 2.82, 2.97, Z0 - 0.13, Z0 - 0.1, WALNUT))
    px = DOOR[0] - 0.4                       # pot with white flowers
    for y, h in ((FLOOR, 0.11), (FLOOR + 0.08, 0.15), (FLOOR + 0.22, 0.13)):
        s.append(wb(px - h, px + h, y, y + 0.09, Z0 - 0.45 - h, Z0 - 0.45 + h, TILE))
    s += flowers(rng, "front", px - 0.15, px + 0.15, FLOOR + 0.3, 0.32, 0.58, WHITE, 45)
    for side, a0, a1 in (("front", -15.95, -14.35), ("front", -18.9, -18.35),
                         ("west", Z0, Z1), ("east", Z0, Z1)):
        d0, d1 = (0.52, 0.85) if side == "front" else (0.1, 0.38)
        s += flowers(rng, side, a0, a1, FLOOR, d0, d1, rng.choice((WHITE, RED, 24)), 110)
    for side, at in (("front", X0 + 0.06), ("front", X1 - 0.06), ("west", Z0 + 0.1)):
        a = at                               # climbing vines on the corners
        for i in range(260):
            y = FLOOR + i * 0.01
            a += rng.uniform(-0.025, 0.025)
            for _ in range(2):
                p, q = a + rng.uniform(-0.16, 0.16), y + rng.uniform(-0.05, 0.05)
                if rng.random() < 0.65 - i * 0.0016:
                    s.append(on(side, p - 0.03, p + 0.03, q - 0.025, q + 0.025, 0.05, 0.1, GREEN))
    mid = (DOOR[0] + DOOR[1]) / 2
    for sgn in (-1, 1):                      # a fence along each side of the path
        x, prev = mid + sgn * 1.15, None
        for n in range(6):
            z = Z0 - 1.9 - n * 0.7
            g = ground(x, z)
            s.append(wb(x - 0.05, x + 0.05, g - 0.1, g + 0.85, z - 0.05, z + 0.05, TIMBER))
            if prev:
                for h in (0.4, 0.7):
                    for t in range(14):
                        u = (t + 0.5) / 14
                        pz = prev[0] + (z - prev[0]) * u
                        y = prev[1] + (g - prev[1]) * u + h
                        s.append(wb(x - 0.025, x + 0.025, y - 0.04, y + 0.04,
                                    pz - 0.03, pz + 0.03, WALNUT))
            prev = (z, g)
    return s


def furniture():
    s = [wb(-16.15, -15.45, FLOOR, 2.38, -7.9, -7.3, WALNUT)]      # chest: the cassette
    for x in (-16.05, -15.59):
        s.append(wb(x, x + 0.04, FLOOR, 2.385, -7.91, -7.29, IRON))
    s += [wb(-15.6, -14.55, 2.92, 2.99, -5.9, -4.5, WALNUT)]       # table
    for x in (-15.55, -14.68):
        for z in (-5.85, -4.62):
            s.append(wb(x, x + 0.08, FLOOR, 2.92, z, z + 0.08, TIMBER))
    s += [wb(-18.45, -17.4, FLOOR, 2.65, -5.2, -3.45, WALNUT),     # bed
          wb(-18.4, -17.45, 2.65, 2.82, -5.15, -3.5, WHITE),
          wb(-18.4, -17.45, 2.82, 2.86, -5.15, -4.1, RED),
          wb(-18.3, -17.55, 2.82, 2.94, -3.95, -3.55, WHITE),
          wb(-18.45, -17.4, FLOOR, 3.15, -3.46, -3.4, TIMBER),
          wb(-18.1 - 0.012, -18.1 + 0.012, 4.1, EAVE, -6.012, -5.988, IRON)]
    for x in (X0 + 1.0, XC, X1 - 1.0):                             # ceiling joists
        s.append(wb(x - 0.07, x + 0.07, EAVE - 0.16, EAVE, Z0 + WALL, Z1 - WALL, TIMBER))
    s.append(wb(X0 + WALL, X1 - WALL, EAVE - 0.16, EAVE - 0.04, -6.07, -5.93, TIMBER))
    return s


def pieces(solids, voxel):
    """Halve a part until each piece fits a micro object's cell budget."""
    pts = [p for corners, _, _ in solids for p in corners]
    size = [max(p[a] for p in pts) - min(p[a] for p in pts) for a in range(3)]
    cells = math.prod(int(v / voxel) + 10 for v in size)
    if cells <= 3_800_000 or len(solids) < 2:
        return [solids]
    a = size.index(max(size))
    ordered = sorted(solids, key=lambda o: sum(p[a] for p in o[0]))
    half = len(ordered) // 2
    return pieces(ordered[:half], voxel) + pieces(ordered[half:], voxel)


def clear_greenery(scenery, z_path):
    mid = (DOOR[0] + DOOR[1]) / 2
    for name in ("isle_forest", "isle_jungle", "isle_palms"):
        c = to_cells(read_layer(os.path.join(scenery, name + ".vxw")))
        gone = [k for k in c
                if 1.5 < world(k[1]) < 9.0 and
                ((X0 - 0.8 < world(k[0]) < X1 + 0.8 and Z0 - 1.4 < world(k[2]) < Z1 + 0.8) or
                 (mid - 1.5 < world(k[0]) < mid + 1.5 and z_path - 4.0 < world(k[2]) < Z0))]
        if gone:
            for k in gone:
                del c[k]
            print("%s: %d voxels cleared" % (name, len(gone)))
            write_layer(scenery, name, c)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    scenery = os.path.abspath(ap.parse_args().scenery)
    ground = barn.ground_heights(scenery, X0 - 2.0, X1 + 2.0, Z0 - 7.0, Z1 + 1.0, 0.25)

    walls = house()
    # the hanging lamp the game lights (game.json house_lamp, unlit material 16)
    TONE[16] = (190, 190, 180)
    fill(walls, -18.2, -18.0, 3.9, 4.1, -6.1, -5.9, 16)
    write_layer(scenery, "isle_house", walls)
    base, z_path = foundation(ground)
    write_layer(scenery, "isle_interiors", base)
    clear_greenery(scenery, z_path)

    hinge = "hinge cottage_door %.3f %.3f 100 1.4" % (DOOR[0], Z0)
    parts = (("frame", frame(), 0.02, "baked"), ("roof", roof_trim(), 0.025, "baked"),
             ("windows", windows(), 0.015, "baked"), ("flowers", flower_boxes(), 0.015, "baked"),
             ("door", door(), 0.02, hinge), ("porch", porch(), 0.015, "baked"),
             ("garden", garden(ground), 0.025, "baked"),
             ("furniture", furniture(), 0.02, "baked indoors"))
    entries = []
    for name, solids, voxel, behaviour in parts:
        cut = pieces(solids, voxel)
        for n, piece in enumerate(cut):
            title = "isle_cottage_" + name + ("_%d" % n if len(cut) > 1 else "")
            entry = barn.write_micro(scenery, title, piece, voxel)
            entry["behaviour"] = behaviour
            entries.append(entry)

    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        man = json.load(fh)
    for l in man["layers"]:
        if l["name"] == "isle_vase_house":     # on the foot, right of the steps
            l["pos"] = [-18.75, FLOOR, -9.6]
    man["layers"] = [l for l in man["layers"]
                     if not l["name"].startswith("isle_cottage_")] + entries
    print("%d cottage objects, %d micro layers in all"
          % (len(entries), sum(l.get("role") == "micro" for l in man["layers"])))
    with open(path + ".tmp-cottage", "w", encoding="utf-8") as fh:
        json.dump(man, fh, indent=1)
    os.replace(path + ".tmp-cottage", path)


if __name__ == "__main__":
    main()
