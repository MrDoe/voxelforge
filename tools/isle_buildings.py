#!/usr/bin/env python3
"""Dress LighthouseIsle's house and barn, and build the upper house on the barn.

Runs after isle_meshes.sh has imported the shells and isle_interiors.py has
furnished them:

    python3 tools/isle_buildings.py [--scenery DIR]

  - sorts every voxel of both shells into roof, wall, frame, trim, foundation
    and floor, and gives each part its own material slot (36-44), bound to the
    textures of tools/isle_building_textures.py; the house walls also get a
    timber frame;
  - replaces the small cupola on the barn roof with a larger upper house: the
    bedroom, reached from the barn floor by an open stair;
  - rebinds the footings under both buildings.

A shell that already wears the new slots is left alone: re-import the meshes
(isle_meshes.sh) to build it again. All positions come from the voxels.
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VOXEL, HALF = 0.1, 51.2
REC = np.dtype([("x", "<u2"), ("y", "<u2"), ("z", "<u2"), ("r", "u1"), ("g", "u1"),
                ("b", "u1"), ("a", "u1"), ("refl", "u1"), ("rough", "u1"), ("mat", "u1"),
                ("tex", "u1"), ("pad", "<u2")])

# material slots and their textures (name, metres per repeat)
TILES, PLASTER, BEAM, STONE, THATCH, BOARDS, FLOOR, TRIM, CLOTH = range(36, 45)
BINDINGS = {TILES: ("tiles", 1.5), PLASTER: ("plaster", 1.7), BEAM: ("beam", 1.0),
            STONE: ("stone", 1.4), THATCH: ("thatch", 1.1), BOARDS: ("boards", 1.5),
            FLOOR: ("floor", 1.6), TRIM: ("trim", 1.1), CLOTH: ("cloth", 0.7)}
LINEN, LAMP = 16, 10
TONE = {TILES: (150, 86, 60), PLASTER: (190, 178, 152), BEAM: (82, 58, 40),
        STONE: (118, 110, 86), THATCH: (150, 118, 76), BOARDS: (140, 86, 54),
        FLOOR: (120, 80, 42), TRIM: (162, 134, 84), CLOTH: (130, 44, 40),
        LINEN: (226, 222, 210), LAMP: (255, 214, 150)}


def read_layer(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"VXWF":
        raise SystemExit("not a .vxw file: " + path)
    n = len(raw)
    for k in range(1, (n - 72) // 16 + 1):
        if struct.unpack_from("<Q", raw, n - 16 * k - 8)[0] == k:
            return np.frombuffer(raw, REC, count=k, offset=n - 16 * k)
    raise SystemExit("no records in " + path)


def to_cells(records):
    return {(int(v["x"]), int(v["y"]), int(v["z"])):
            [int(v["mat"]), int(v["r"]), int(v["g"]), int(v["b"]), int(v["refl"]),
             int(v["rough"]), int(v["tex"])] for v in records}


def write_layer(scenery, name, cells):
    voxels = [dict(x=k[0], y=k[1], z=k[2], mat=c[0], r=c[1], g=c[2], b=c[3], refl=c[4],
                   rough=c[5], **({"tex": c[6]} if c[6] else {}))
              for k, c in sorted(cells.items())]
    if len(voxels) > 200000:
        raise SystemExit("%s: %d voxels, write_object takes 200000" % (name, len(voxels)))
    request = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {
        "name": "write_object", "arguments": {"name": name, "voxels": voxels}}},
        separators=(",", ":")) + "\n"
    p = subprocess.run([os.path.join(ROOT, "build", "vf_mcp")], input=request, cwd=ROOT,
                       capture_output=True, text=True, timeout=1800,
                       env=dict(os.environ, VF_SCENERY=scenery))
    if "wrote %d voxels" % len(voxels) not in p.stdout:
        raise SystemExit("writing %s failed: %s" % (name, (p.stdout + p.stderr)[-800:]))
    print("%s: %d voxels" % (name, len(voxels)))


def world(i):
    return i * VOXEL - HALF


def index(m):
    return int(round((m + HALF) / VOXEL))


class Frame:
    """A building's own axes: u across (east), v along (north), in metres from
    its centre, found from the walls (imports are turned a little)."""

    def __init__(self, points):
        x, z = points[:, 0], points[:, 1]
        best = None
        for deg in np.arange(-40.0, 40.01, 0.25):
            t = math.radians(deg)
            u = x * math.cos(t) - z * math.sin(t)
            v = x * math.sin(t) + z * math.cos(t)
            lo_u, hi_u = np.percentile(u, [0.3, 99.7])
            lo_v, hi_v = np.percentile(v, [0.3, 99.7])
            area = (hi_u - lo_u) * (hi_v - lo_v)
            if best is None or area < best[0]:
                best = (area, t, 0.5 * (lo_u + hi_u), 0.5 * (lo_v + hi_v),
                        0.5 * (hi_u - lo_u), 0.5 * (hi_v - lo_v))
        _, self.t, self.u0, self.v0, self.half_u, self.half_v = best

    def local(self, x, z):
        c, s = math.cos(self.t), math.sin(self.t)
        return x * c - z * s - self.u0, x * s + z * c - self.v0

    def place(self, u, v):
        c, s = math.cos(self.t), math.sin(self.t)
        u, v = u + self.u0, v + self.v0
        return u * c + v * s, -u * s + v * c


def frame_of(cells, floor_y):
    pts = np.array([(world(k[0]), world(k[2])) for k in cells
                    if floor_y + 0.5 < world(k[1]) < floor_y + 1.6])
    return Frame(pts)


def dress(cell, mat):
    tone = TONE[mat]
    jitter = ((cell[1] * 7 + cell[2] * 13 + cell[3] * 5) % 9) - 4
    cell[0] = mat
    cell[1:4] = [max(0, min(255, t + jitter)) for t in tone]
    cell[4], cell[5] = 0, 240          # dry wood, stone and cloth do not mirror
    cell[6] = 0


# ---------------- the house: clay tiles, timber frame, stone foot --------------

def style_house(cells):
    if not any(c[0] == 4 for c in cells.values()):
        print("isle_house: already dressed")
        return False
    floor_y = world(min(k[1] for k in cells))
    f = frame_of(cells, floor_y)
    wall_above = {}  # column -> highest wall cell
    for k, c in cells.items():
        if c[0] == 4:
            wall_above[(k[0], k[2])] = max(wall_above.get((k[0], k[2]), 0), k[1])
    frames = {k for k, c in cells.items()
              if c[0] == 7 and wall_above.get((k[0], k[2]), 0) > k[1]}
    for k, c in cells.items():
        y = world(k[1]) - floor_y
        u, v = f.local(world(k[0]), world(k[2]))
        if c[0] == 7:
            if y <= 0.45:
                dress(c, STONE)
            elif c[1] > 30:                      # the porch's own brown
                dress(c, BEAM)
            elif k in frames or y < 1.1:
                dress(c, BEAM)
            else:
                dress(c, TILES)
            continue
        if c[0] != 4:
            continue
        if y <= 0.25 and abs(u) < f.half_u - 0.35 and abs(v) < f.half_v - 0.35:
            dress(c, FLOOR)
        elif y <= 0.55:
            dress(c, STONE)
        else:
            # which wall: the one this cell is nearest to
            side = f.half_u - abs(u) < f.half_v - abs(v)
            s, half = (v, f.half_v) if side else (u, f.half_u)
            corner = half - abs(s) < 0.22
            panel = 1.3
            k_ = math.floor((s + half) / panel)
            t = (s + half) / panel - k_
            band = any(abs(y - b) < 0.09 for b in (0.62, 2.35, 4.15))
            low, high = (0.7, 2.28) if y < 2.35 else (2.42, 4.08)
            h = (y - low) / (high - low)
            brace = 0 <= h <= 1 and k_ % 3 != 1 and abs(t - (h if k_ % 2 else 1 - h)) < 0.075
            post = t < 0.1
            dress(c, BEAM if corner or band or post or brace else PLASTER)
    return True


# ---------------- the barn and the house on its roof ---------------------------

def style_barn(cells):
    if not any(c[0] in (5, 6) for c in cells.values()):
        print("isle_barn: already dressed")
        return None
    floor_y = world(min(k[1] for k in cells))
    f = frame_of(cells, floor_y)
    for k, c in cells.items():
        y = world(k[1]) - floor_y
        u, v = f.local(world(k[0]), world(k[2]))
        inside = abs(u) < f.half_u - 0.35 and abs(v) < f.half_v - 0.35
        if y <= 0.25 and inside:
            dress(c, FLOOR)
        elif y <= 0.5:
            dress(c, STONE)
        elif c[0] == 5:
            dress(c, TRIM)
        elif c[1] - c[2] < 12:
            dress(c, THATCH)
        elif c[1] < 62:
            dress(c, BOARDS)
        else:
            dress(c, BEAM)
    return f, floor_y


def build_upper_house(cells, f, floor_y):
    top = max(world(k[1]) for k in cells)
    cupola = np.array([f.local(world(k[0]), world(k[2])) for k in cells
                       if world(k[1]) > top - 1.1])
    cu, cv = 0.5 * (cupola.min(0) + cupola.max(0))
    ground = floor_y + 0.15
    # the main roof's ridge: the highest voxel away from the cupola
    ridge = max(world(k[1]) for k in cells
                if abs(f.local(world(k[0]), world(k[2]))[1] - cv) > 2.75)
    slope = 0.72

    def main_roof(u):
        return ridge - slope * abs(u)

    half = 2.3                      # outer half width and depth (was about 1.9)
    inner = half - 0.2
    floor = ridge - 0.75            # top of the new floor
    eaves = floor + 2.05
    peak = eaves + 1.45
    # the stair: along one side, climbing north from near the door. The plan
    # below is drawn on the west side; `flip` mirrors it to the east, away from
    # the corner the cottage reaches into
    flip = -1.0
    stair_u0, stair_u1 = -1.85, -0.9
    rise_total = floor - ground
    steps = int(math.ceil(rise_total / 0.24))
    rise, tread = rise_total / steps, 0.22
    v_top = 1.65
    v_foot = v_top - steps * tread
    headroom = 2.75               # the player (1.7 m) and its width: two steps ahead
    open_from = next(i for i in range(steps)
                     if ground + rise * (i + 1) + headroom > floor - 0.15)
    well_v0 = v_foot + open_from * tread

    def step_of(v):
        return int(math.floor((v - (cv + v_foot)) / tread))

    # 1. take away the old cupola and everything in the way
    for k in list(cells):
        x, y, z = world(k[0]), world(k[1]), world(k[2])
        u, v = f.local(x, z)
        du, dv = u - cu, v - cv
        near = abs(du) < half + 0.35 and abs(dv) < half + 0.35
        if near and y > main_roof(u) + 0.22:
            del cells[k]
        elif abs(du) < inner and abs(dv) < inner and y > floor - 0.15:
            del cells[k]
        elif (stair_u0 - 0.15 <= du * flip <= stair_u1 + 0.15 and
              v_foot - 0.35 <= v - cv < v_foot + 0.6 and ground + 0.05 < y < ground + 3.0):
            del cells[k]        # the way to the first step (the barn's inner front wall)
        elif stair_u0 - 0.05 <= du * flip <= stair_u1 + 0.05:
            i = step_of(v)
            if 0 <= i < steps:
                h = ground + rise * (i + 1)
                if h - 0.05 < y < min(h + headroom, floor):
                    del cells[k]

    def put(u, y, v, mat, keep=False):
        x, z = f.place(cu + flip * u, cv + v)
        k = (index(x), index(y), index(z))
        if keep and k in cells:
            return
        c = [mat, k[0], k[1], k[2], 60, 200, 0]   # position seeds the jitter
        dress(c, mat)
        if mat == LAMP:
            c[1:6] = [255, 214, 150, 40, 150]
        cells[k] = c

    def box(u0, u1, y0, y1, v0, v1, mat, keep=False, step=0.05):
        for u in np.arange(u0, u1 + 1e-6, step):
            for y in np.arange(y0, y1 + 1e-6, 0.05):
                for v in np.arange(v0, v1 + 1e-6, step):
                    put(float(u), float(y), float(v), mat, keep)

    def in_well(u, v):
        return stair_u0 <= u <= stair_u1 and well_v0 <= v <= v_top

    # 2. floor boards, with the stairwell open
    for u in np.arange(-inner, inner + 1e-6, 0.05):
        for v in np.arange(-inner, inner + 1e-6, 0.05):
            if not in_well(u, v):
                for y in (floor - 0.15, floor - 0.05):
                    put(float(u), float(y), float(v), FLOOR)

    # 3. walls with windows: (wall, centre along it, half width, sill, head)
    windows = [("s", -0.95, 0.38, 0.75, 1.6), ("s", 0.95, 0.38, 0.75, 1.6),
               ("n", 0.55, 0.45, 0.75, 1.6), ("e", -0.7, 0.4, 0.75, 1.55),
               ("e", 1.15, 0.35, 0.75, 1.55), ("w", -1.0, 0.4, 0.75, 1.55)]

    def wall_top(u):
        return eaves + (peak - eaves) * max(0.0, 1.0 - abs(u) / half)

    for side in "snew":
        for a in np.arange(-half, half + 1e-6, 0.05):
            across = side in "sn"
            u = float(a) if across else (half - 0.1) * (1 if side == "e" else -1)
            base = min(main_roof(cu + flip * u), floor) - 0.35
            high = wall_top(u) - 0.1 if across else eaves
            for y in np.arange(base, high + 1e-6, 0.05):
                rel = float(y) - floor
                hole = trim = False
                for w, c, hw, sill, head in windows:
                    if w != side:
                        continue
                    d = abs(float(a) - c)
                    if d <= hw and sill <= rel <= head:
                        hole = True
                        if d < 0.045 or abs(rel - 0.5 * (sill + head)) < 0.045:
                            hole, trim = False, True        # glazing bars
                    elif d <= hw + 0.14 and sill - 0.14 <= rel <= head + 0.14:
                        trim = True
                if hole:
                    continue
                frame = (half - abs(a) < 0.2 or abs(rel + 0.05) < 0.09 or
                         abs(rel - (eaves - floor)) < 0.09 or
                         (across and rel > eaves - floor and abs(a) < 0.08))
                mat = TRIM if trim else BEAM if frame else BOARDS
                for t in (0.0, 0.1):
                    if across:
                        v = (half - t) * (1 if side == "n" else -1)
                        put(float(a), float(y), float(v), mat)
                    else:
                        put(u + (-t if side == "e" else t), float(y), float(a), mat)
        # window sills stand proud of the wall
        for w, c, hw, sill, head in windows:
            if w != side:
                continue
            for a in np.arange(c - hw - 0.15, c + hw + 0.15 + 1e-6, 0.05):
                if side in "sn":
                    v = (half + 0.1) * (1 if side == "n" else -1)
                    put(float(a), floor + sill - 0.1, float(v), BEAM)
                else:
                    u = (half + 0.05) * (1 if side == "e" else -1)
                    put(float(u), floor + sill - 0.1, float(a), BEAM)

    # 4. thatched gable roof with barge boards and a ridge beam
    over = 0.4
    for u in np.arange(-half - over, half + over + 1e-6, 0.05):
        y = eaves + (peak - eaves) * (1.0 - abs(u) / half)
        for v in np.arange(-half - over, half + over + 1e-6, 0.05):
            edge = half + over - abs(v) < 0.09
            for t in (0.0, 0.1, 0.2):
                put(float(u), float(y + t), float(v), BEAM if edge and t < 0.15 else THATCH)
    box(-0.1, 0.1, peak + 0.22, peak + 0.32, -half - over - 0.1, half + over + 0.1, BEAM)
    # tie beams under the roof, seen from the bed
    for v in (-1.0, 0.9):
        box(-inner, inner, eaves - 0.02, eaves + 0.08, v - 0.05, v + 0.05, BEAM)

    # 5. the stair: treads with risers on two strings, a handrail on the room
    # side. The lower flight, too low to walk under, is boarded down to the floor
    for i in range(steps):
        h = ground + rise * (i + 1)
        v0 = v_foot + i * tread
        closed = h - ground < 2.0
        box(stair_u0 + 0.08, stair_u1 - 0.08, h - 0.12, h - 0.02, v0, v0 + tread, FLOOR)
        box(stair_u0 + 0.08, stair_u1 - 0.08, h - rise - 0.02, h - 0.12, v0, v0 + 0.04,
            BOARDS)
        for u in (stair_u0, stair_u1):
            box(u - 0.03, u + 0.03, ground - 0.05 if closed else h - 0.32, h - 0.02,
                v0, v0 + tread, BEAM if not closed else BOARDS)
            box(u - 0.04, u + 0.04, max(ground - 0.05, h - 0.3), h - 0.02, v0,
                v0 + tread, BEAM)
        if h > floor - 0.9:
            continue                # the top steps are open: one steps off here
        box(stair_u1, stair_u1 + 0.02, h + 0.85, h + 0.93, v0, v0 + tread, TRIM)
        if i % 4 == 0:
            box(stair_u1, stair_u1 + 0.02, h - 0.1, h + 0.9, v0, v0 + 0.06, BEAM)
    # the sides of the well where it cuts through the old roof
    for i in range(open_from - 4, steps):
        h = ground + rise * (i + 1)
        v0 = v_foot + i * tread
        for u in (stair_u0 - 0.1, stair_u1 + 0.1):
            lo = main_roof(cu + flip * u) - 0.85
            if lo < floor - 0.2 and h + 1.9 > lo:
                box(u - 0.02, u + 0.02, max(lo, h + 0.2), floor - 0.2, v0, v0 + tread, BOARDS,
                    keep=True)
    # rail round the opening upstairs (open where the stair arrives)
    for u0, u1, v0, v1 in ((stair_u1 + 0.1, stair_u1 + 0.14, well_v0, v_top - 0.55),
                           (stair_u0, stair_u1 + 0.14, well_v0 - 0.12, well_v0 - 0.08)):
        box(u0, u1, floor + 0.85, floor + 0.93, v0, v1, TRIM)
        for p in np.linspace(0, 1, 4):
            pu, pv = u0 + (u1 - u0) * p, v0 + (v1 - v0) * p
            box(pu - 0.04, pu + 0.04, floor, floor + 0.9, pv - 0.04, pv + 0.04, BEAM)

    # 6. the bedroom
    y = floor
    box(0.75, 1.9, y + 0.05, y + 0.25, -1.9, 0.15, BEAM)              # bed frame
    box(0.85, 1.8, y + 0.3, y + 0.42, -1.8, 0.05, LINEN)              # mattress
    box(0.82, 1.83, y + 0.43, y + 0.5, -1.2, 0.08, CLOTH)             # blanket
    box(1.0, 1.65, y + 0.45, y + 0.56, -1.75, -1.45, LINEN)           # pillow
    box(0.75, 1.9, y + 0.05, y + 0.85, -2.05, -1.93, BEAM)            # headboard
    box(0.95, 1.75, y + 0.05, y + 0.45, 0.4, 0.8, BOARDS)             # chest
    box(0.95, 1.75, y + 0.46, y + 0.5, 0.4, 0.8, BEAM)
    for lu in (0.55, 1.45):                                           # desk
        for lv in (1.5, 1.85):
            box(lu - 0.04, lu + 0.04, y, y + 0.7, lv - 0.04, lv + 0.04, BEAM)
    box(0.45, 1.55, y + 0.72, y + 0.8, 1.4, 1.95, FLOOR)
    box(0.9, 1.2, y + 0.05, y + 0.42, 0.95, 1.2, TRIM)                # stool
    box(-0.7, 0.55, y - 0.04, y + 0.0, -1.35, -0.15, CLOTH)           # rug
    box(-1.95, -1.75, y + 1.2, y + 1.25, -1.7, -0.6, BEAM)            # shelf
    for sv, mat in ((-1.55, TRIM), (-1.2, CLOTH), (-0.85, LINEN)):
        box(-1.9, -1.75, y + 1.3, y + 1.52, sv, sv + 0.14, mat)
    # a lantern hung from the front tie beam
    box(-0.02, 0.02, eaves - 0.35, eaves - 0.05, -1.0, -0.98, BEAM)
    box(-0.05, 0.05, eaves - 0.5, eaves - 0.4, -1.04, -0.94, LAMP)

    def at(u, y, v):
        x, z = f.place(cu + flip * u, cv + v)
        return [round(x, 2), round(y, 2), round(z, 2)]

    return dict(floor=round(floor, 2), ground=round(ground, 2),
                stair_foot=at(-1.37, ground, v_foot - 0.45),
                stair_head=at(-1.37, floor, v_top + 0.3),
                room=at(-0.1, floor, 0.9), bed=at(1.3, floor + 0.45, -0.9),
                lamp=at(0.0, eaves - 0.47, -0.99), desk=at(1.0, floor + 0.84, 1.68),
                stair=[at(-1.37, ground + rise_total * q, v_foot + (v_top - v_foot) * q)
                       for q in (0.25, 0.5, 0.75, 1.0)])


def partition(barn, house, f, floor_y):
    """Where the cottage shell reaches into the barn, close that corner off with
    a plank wall, so no cottage roof sticks into the barn."""
    def barn_inside(u, v):
        return abs(u) < f.half_u - 0.25 and abs(v) < f.half_v - 0.25

    inside = [(world(k[0]), world(k[2])) for k in house
              if barn_inside(*f.local(world(k[0]), world(k[2])))]
    if not inside:
        return
    pts = np.array(inside)
    east, north = pts[:, 0].max() + 0.1, pts[:, 1].max() + 0.1
    ridge = {}                          # column -> underside of the barn roof
    for k, c in barn.items():
        if c[0] == THATCH:
            col = (k[0], k[2])
            ridge[col] = min(ridge.get(col, 10 ** 6), k[1])
    count = 0
    xs = np.arange(world(min(k[0] for k in barn)), east + 1e-6, 0.1)
    zs = np.arange(world(min(k[2] for k in barn)), north + 1e-6, 0.1)
    line = [(east - t, float(z)) for z in zs for t in (0.0, 0.1)]
    line += [(float(x), north - t) for x in xs for t in (0.0, 0.1)]
    for x, z in line:
        if not barn_inside(*f.local(x, z)):
            continue
        i, k_ = index(x), index(z)
        top = ridge.get((i, k_), index(floor_y + 2.6))
        for j in range(index(floor_y) + 1, top):
            if (i, j, k_) not in barn:
                c = [BOARDS, i, j, k_, 0, 240, 0]
                dress(c, BEAM if j in (index(floor_y + 2.3), top - 1) or
                      (i + k_) % 14 == 0 else BOARDS)
                barn[(i, j, k_)] = c
                count += 1
    print("partition: %d voxels along x %.1f and z %.1f" % (count, east, north))


def move_barn_lantern(cells, barn):
    """The barn's lantern crate stood in the corner the partition now closes:
    mirror it to the other side of the door. Returns where its lamp is."""
    xs = [world(k[0]) for k in barn]
    zs = [world(k[2]) for k in barn]
    old_x, new_x, z = min(xs) + 1.3, max(xs) - 1.3, min(zs) + 1.6
    floor_y = world(min(k[1] for k in barn))
    crate = [k for k, c in cells.items()
             if c[0] in (6, LAMP) and abs(world(k[0]) - old_x) < 0.45 and
             abs(world(k[2]) - z) < 0.45 and floor_y < world(k[1]) < floor_y + 1.3]
    if not crate:
        return None
    shift = index(new_x) - index(old_x)
    moved = {(k[0] + shift, k[1], k[2]): cells.pop(k) for k in crate}
    cells.update(moved)
    lamp = [k for k, c in moved.items() if c[0] == LAMP]
    return [round(world(v), 2) for v in lamp[0]] if lamp else None


def clear_vegetation(scenery, buildings):
    """Trees planted next to a building grew through its walls and roof, and
    path stones lie on its floor: what lies inside the walls goes."""
    for name in ("isle_forest", "isle_jungle", "isle_palms", "path_lighthouse_barn"):
        cells = to_cells(read_layer(os.path.join(scenery, name + ".vxw")))
        inside = []
        for k in cells:
            x, y, z = world(k[0]), world(k[1]), world(k[2])
            for f, floor_y, top in buildings:
                u, v = f.local(x, z)
                if abs(u) < f.half_u and abs(v) < f.half_v and floor_y < y < top:
                    inside.append(k)
                    break
        if inside:
            for k in inside:
                del cells[k]
            print("%s: %d voxels cleared out of the buildings" % (name, len(inside)))
            write_layer(scenery, name, cells)


def restyle_footings(cells, frames):
    """The slabs isle_interiors.py puts under the buildings: stone outside,
    boards where one walks inside."""
    n = 0
    for k, c in cells.items():
        if c[0] != 4 or not (100 <= c[1] <= 135):
            continue
        x, z = world(k[0]), world(k[2])
        for f, floor_y in frames:
            u, v = f.local(x, z)
            if abs(u) < f.half_u + 1.2 and abs(v) < f.half_v + 1.2:
                inside = abs(u) < f.half_u - 0.15 and abs(v) < f.half_v - 0.15
                top = (k[0], k[1] + 1, k[2]) not in cells
                dress(c, FLOOR if inside and top else STONE)
                n += 1
                break
    return n


def bind_textures(scenery):
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        man = json.load(fh)
    keep = [e for e in man.get("textures", []) if e.get("mat") not in BINDINGS]
    for mat, (name, scale) in BINDINGS.items():
        keep.append({"file": "textures/isle_bld_%s.png" % name, "mat": mat, "scale": scale})
    man["textures"] = keep
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(man, fh, indent=1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    scenery = os.path.abspath(args.scenery)

    def load(name):
        return to_cells(read_layer(os.path.join(scenery, name + ".vxw")))

    house, barn, inner = load("isle_house"), load("isle_barn"), load("isle_interiors")
    house_floor = world(min(k[1] for k in house))
    house_frame = frame_of(house, house_floor)
    barn_floor = world(min(k[1] for k in barn))
    barn_frame = frame_of(barn, barn_floor)
    barn_top = world(max(k[1] for k in barn))

    if style_house(house):
        write_layer(scenery, "isle_house", house)
    styled = style_barn(barn)
    if styled:
        partition(barn, house, *styled)      # the upper house then clears its room
        info = build_upper_house(barn, *styled)
        write_layer(scenery, "isle_barn", barn)
        print("upper house:", json.dumps(info))
    lamp = move_barn_lantern(inner, barn) if styled else None
    if lamp:
        print("barn lantern now at", lamp, "(game.json region barn_lamp)")
    if restyle_footings(inner, [(house_frame, house_floor), (barn_frame, barn_floor)]) or lamp:
        write_layer(scenery, "isle_interiors", inner)
    clear_vegetation(scenery, [(barn_frame, barn_floor, barn_top)])
    bind_textures(scenery)      # last: the writer above rewrites the manifest


if __name__ == "__main__":
    main()
