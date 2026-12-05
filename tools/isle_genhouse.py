#!/usr/bin/env python3
"""Author the generator house by the windmill, and its moving parts.

    VF_SCENERY=LighthouseIsle python3 tools/isle_genhouse.py

Writes with build/vf_mcp and build/vf_microvox:
  isle_genhouse.vxw                    the building and the dynamo (world layer)
  micro/isle_genhouse_door.vxw         the door swung open (world.json layer)
  micro/isle_genhouse_door_closed.vxw  the locked door (game.json machine)
  micro/isle_genhouse_gear.vxw         the wall gear, spins with power
  micro/isle_genhouse_flywheel.vxw     the dynamo's flywheel, spins with power
  micro/isle_genhouse_gauge.vxw        the pressure gauge in the gable
  micro/isle_genkey.vxw                the key (game.json prop)

Manifest entries and the quest are authored in world.json and game.json. All
positions below are world metres (+x east, +z north, y up).

Materials: world voxels take their look from the texture bound to their slot
(their own colour is not used), so the metals are textures this script draws
into scenery/LighthouseIsle/textures and world.json binds to slots 25-30. None
of those slots is a game surface, so the spade cannot take the house. Glass is
authored lit (slot 10); game.json regions darken it until the windmill gives
power.

The house is old: dark rusted steel, with moss lying on whatever faces the sky
(the moss picture of slot 18 over the same cells) and small tufts hanging from
the roof edges. The tufts are leaf cards: tools/isle_trees.py puts moss_cards()
into tree_cards.bin, so run that too after changing the roof.
"""
import math
import os
import random

import numpy as np
from PIL import Image, ImageDraw

from isle_micro import PLAIN, Cells
from isle_nature import HALF, SCENERY, VOXEL, Layer, h3

STONE, GLOW, MOSS_TEX = 20, 10, 18
M_PLATE, M_BRASS, M_IRON, M_COPPER, M_ROOF, M_FLOOR = range(25, 31)

# weathered metals: what was brass is rusty frame steel now
BRONZE = (100, 76, 58)
IRON = (56, 48, 42)
IRON_DARK = (34, 30, 28)
IRON_PLATE = (74, 68, 62)
BRASS = (108, 62, 36)
BRASS_LIGHT = (162, 108, 62)
COPPER = (116, 60, 34)
COPPER_DARK = (82, 44, 28)
VERDIGRIS = (74, 98, 78)
GAUGE_RIM = (150, 116, 62)           # the one fitting somebody still wipes
KEY_BRASS = (184, 138, 62)           # the key stays bright, to be found
KEY_BRASS_LIGHT = (214, 172, 88)
FOOTING = (126, 120, 112)
DIAL = (196, 186, 160)
NEEDLE = (150, 30, 20)
AMBER = (255, 176, 86)

# the building
FLOOR = 2.70                       # top of the floor, above the highest ground
X0, X1 = 11.3, 14.7                # outer faces of the west and east walls
Z0, Z1 = -6.7, -3.7                # outer faces of the south and north walls
WALL = 0.2
EAVE = 5.1
ZC = (Z0 + Z1) / 2
ROOF_HALF, ROOF_RISE = 1.65, 0.90
DOOR_Z0, DOOR_Z1, DOOR_TOP = -5.7, -4.7, 4.8
CHIMNEY = (11.95, -6.05)
GEAR_AT = (12.35, 4.15, Z0 - 0.17)         # centre of the south wall gear
FLYWHEEL_AT = (12.50, 3.55, -5.98)
GAUGE_AT = (X1 + 0.1, 5.56, ZC)       # standing on the door arch
PORTHOLES = [("south", 13.85), ("north", 12.35), ("north", 13.65)]
PORTHOLE_Y = 4.05
DRIVE = ((14.75, 4.95, -4.15), (17.38, 4.95, -2.66))   # shaft to the windmill


def seg(p, a, b):
    """Distance from p to segment a-b, and the position along it in metres."""
    ab = [b[i] - a[i] for i in range(3)]
    n = sum(v * v for v in ab)
    t = max(0.0, min(1.0, sum((p[i] - a[i]) * ab[i] for i in range(3)) / n))
    d = math.dist(p, [a[i] + ab[i] * t for i in range(3)])
    return d, t * math.sqrt(n)


def inside(v, lo, hi):
    return lo <= v < hi


def box(p, lo, hi):
    return all(lo[i] <= p[i] < hi[i] for i in range(3))


SLOT = {BRASS: M_BRASS, BRASS_LIGHT: M_BRASS, IRON: M_IRON, IRON_DARK: M_IRON,
        IRON_PLATE: M_FLOOR, COPPER: M_COPPER, COPPER_DARK: M_COPPER,
        VERDIGRIS: M_ROOF}


def paint(rgb, refl=120, rough=110, amp=7):
    slot = SLOT.get(rgb, M_PLATE)
    if slot == M_IRON:
        refl, rough = 60, 170
    return slot, rgb, refl, rough, amp


def metal(rgb):
    return paint(rgb, 70, 180, 6)


def stone(rgb=FOOTING):
    return STONE, rgb, 50, 210, 9


def glass():
    return GLOW, AMBER, 60, 120, 4


def roof_y(z):
    q = (z - ZC) / ROOF_HALF
    return EAVE + ROOF_RISE * math.sqrt(max(0.0, 1.0 - q * q))


# ------------------------------------------------------------------ inside --
def dynamo(p):
    x, y, z = p
    # stone bed
    if box(p, (11.5, 2.7, -6.2), (12.3, 3.0, -4.3)):
        return stone((104, 98, 92))
    # the drum with its copper windings
    r = math.hypot(x - 11.9, y - 3.5)
    if r <= 0.46 and inside(z, -6.1, -4.5):
        if z < -5.9 or z >= -4.7:
            return metal(BRASS if r > 0.2 else IRON)
        return metal(BRASS if int((z + 6.1) / 0.1) % 4 == 0 else COPPER)
    # gearbox with the empty socket for the drive cog, facing the door
    if box(p, (12.3, 3.1, -5.45), (12.5, 3.8, -4.95)):
        hub = math.hypot(y - 3.45, z + 5.2)
        if x >= 12.4:
            if hub < 0.12:
                return paint(IRON_DARK, 20, 230, 2)
            if hub < 0.21:
                return metal(BRASS_LIGHT)
        corner = (y < 3.2 or y >= 3.7) and (z < -5.35 or z >= -5.05)
        return metal(BRASS if corner else IRON)
    # flywheel axle
    if inside(x, 12.3, 12.5) and math.hypot(y - FLYWHEEL_AT[1], z - FLYWHEEL_AT[2]) < 0.08:
        return metal(IRON)
    # lever
    if box(p, (12.2, 2.7, -4.45), (12.3, 3.75, -4.35)):
        return metal(IRON)
    if math.dist(p, (12.25, 3.82, -4.4)) < 0.11:
        return metal(BRASS_LIGHT)
    # steam pipes up into the roof
    for pz in (-6.2, -4.3):
        if math.hypot(x - 11.68, z - pz) < 0.1 and inside(y, 3.0, roof_y(pz) + 0.05):
            return metal(BRASS if inside(y % 0.7, 0.0, 0.1) else COPPER)
    return None


def hanging_lamp(p):
    lx, lz = 13.15, ZC
    r = math.hypot(p[0] - lx, p[2] - lz)
    y = p[1]
    if inside(y, 4.65, 4.95) and r < 0.13:
        return glass()
    if inside(y, 4.95, 5.05) and r < 0.2:
        return metal(BRASS)
    if inside(y, 4.55, 4.65) and r < 0.09:
        return metal(BRASS)
    if inside(y, 5.05, roof_y(lz) - 0.1) and box(p, (13.1, 0, ZC - 0.05), (13.2, 9, ZC + 0.05)):
        return metal(IRON)
    return None


# ----------------------------------------------------------------- outside --
def porthole(p):
    """Glass flush in the wall, with a brass ring standing proud of it."""
    x, y, z = p
    for side, cx in PORTHOLES:
        face = Z0 if side == "south" else Z1
        out = face - z if side == "south" else z - face   # >0 outside the wall
        r = math.hypot(x - cx, y - PORTHOLE_Y)
        if -WALL < out <= 0.0 and r < 0.24:
            cross = abs(x - cx) < 0.05 or abs(y - PORTHOLE_Y) < 0.05
            return metal(IRON) if cross and out > -0.1 else glass()
        if -0.01 < out <= 0.1 and 0.24 <= r < 0.38:
            rivet = int((math.atan2(y - PORTHOLE_Y, x - cx) + math.pi) / (math.pi / 4) * 2) % 2
            return metal(BRASS_LIGHT if rivet else BRASS)
    return None


def walls(p):
    x, y, z = p
    in_outer = X0 <= x < X1 and Z0 <= z < Z1
    in_room = X0 + WALL <= x < X1 - WALL and Z0 + WALL <= z < Z1 - WALL
    doorway = x >= X1 - WALL - 0.01 and DOOR_Z0 <= z < DOOR_Z1 and FLOOR <= y < DOOR_TOP

    # corner posts with brass finials
    for px in (X0, X1):
        for pz in (Z0, Z1):
            if abs(x - px) < 0.16 and abs(z - pz) < 0.16 and inside(y, 2.6, 5.35):
                band = inside(y, 2.7, 2.9) or inside(y, 5.05, 5.25)
                return metal(BRASS if band else COPPER)
            if math.dist(p, (px, 5.45, pz)) < 0.16:
                return metal(BRASS_LIGHT)

    if doorway:
        return None
    if in_outer and not in_room and inside(y, FLOOR, max(EAVE, roof_y(z) - 0.15)):
        if inside(y, 3.0, 3.1) or inside(y, 5.0, 5.1):
            return metal(BRASS)
        return paint(BRONZE)

    # ribs and bands standing proud of the wall
    shell = X0 - 0.1 <= x < X1 + 0.1 and Z0 - 0.1 <= z < Z1 + 0.1 and not in_outer
    if shell and inside(y, FLOOR - 0.1, EAVE):
        if inside(y, 3.0, 3.1) or inside(y, 5.0, 5.1):
            if not (x >= X1 and DOOR_Z0 - 0.1 <= z < DOOR_Z1 + 0.1):
                return metal(BRASS)
    return None


def doorway_dressing(p):
    x, y, z = p
    if not inside(x, X1, X1 + 0.1):
        return None
    zc = (DOOR_Z0 + DOOR_Z1) / 2
    jamb = (inside(z, DOOR_Z0 - 0.12, DOOR_Z0) or inside(z, DOOR_Z1, DOOR_Z1 + 0.12))
    if jamb and inside(y, FLOOR, DOOR_TOP + 0.1):
        return metal(BRASS_LIGHT if int(y / 0.1) % 4 == 0 else BRASS)
    r = math.hypot(z - zc, y - DOOR_TOP)
    if y >= DOOR_TOP and 0.5 <= r < 0.66:
        return metal(BRASS)
    return None


def door_lantern(p):
    lz = -4.28
    if box(p, (14.8, 4.15, lz - 0.1), (15.0, 4.45, lz + 0.1)):
        return glass()
    if box(p, (14.8, 4.45, lz - 0.15), (15.05, 4.55, lz + 0.15)):
        return metal(IRON)
    if box(p, (14.8, 4.05, lz - 0.1), (15.0, 4.15, lz + 0.1)):
        return metal(BRASS)
    if box(p, (14.7, 4.45, lz - 0.05), (14.8, 4.55, lz + 0.05)):
        return metal(IRON)
    return None


def roof(p):
    x, y, z = p
    if not (X0 - 0.2 <= x < X1 + 0.2) or abs(z - ZC) > ROOF_HALF + 0.05 or y < EAVE - 0.05:
        return None
    top = roof_y(z)
    gable = (inside(x, X0, X0 + WALL) or inside(x, X1 - WALL, X1)) and EAVE <= y < top - 0.1
    if abs(z - ZC) <= ROOF_HALF and top - 0.22 <= y < top:
        if x < X0 - 0.05 or x >= X1 + 0.05:
            return metal(BRASS)
        if abs(z - ZC) < 0.15:
            return metal(BRASS)
        return paint(VERDIGRIS, 140, 100, 10)
    if gable:
        spoke = math.hypot(z - ZC, y - 5.55)
        return paint(BRONZE)
    return None


def chimney(p):
    x, y, z = p
    r = math.hypot(x - CHIMNEY[0], z - CHIMNEY[1])
    if inside(y, 5.2, 6.75) and r < 0.24:
        return metal(BRASS) if inside(y, 6.0, 6.1) or inside(y, 6.55, 6.65) else paint(IRON, 90, 150)
    if inside(y, 6.75, 6.95) and r < 0.34:
        return metal(IRON_DARK if y > 6.85 and r < 0.2 else BRASS)
    return None


def pipes(p):
    # (the shaft that brings the windmill's power in is a fine mesh of
    # tools/isle_windpump.py, from DRIVE[0] to the tower)
    # two runs low along the south wall, turning into the ground
    y_run, z_run = 2.95, Z0 - 0.22
    for a, b in (((11.5, y_run, z_run), (14.3, y_run, z_run)),
                 ((14.3, y_run, z_run), (14.3, 1.4, z_run))):
        d, s = seg(p, a, b)
        if d < 0.2 and 0.3 < s % 1.0 < 0.5:
            return metal(BRASS)
        if d < 0.15:
            return metal(COPPER_DARK)
    # the axle of the wall gear
    if inside(p[2], GEAR_AT[2], Z0) and math.hypot(p[0] - GEAR_AT[0], p[1] - GEAR_AT[1]) < 0.09:
        return metal(IRON)
    return None


def ground_work(p):
    x, y, z = p
    # steps up to the door, from the east
    if -5.9 <= z < -4.5 and y >= 0.9:
        for lo, hi, top in ((14.8, 15.1, 2.5), (15.1, 15.4, 2.3), (15.4, 15.7, 2.1)):
            if lo <= x < hi and y < top:
                nose = x >= hi - 0.1 and y >= top - 0.1
                return metal(BRASS) if nose else stone()
    # footing: from below the slope up to the floor
    if X0 - 0.1 <= x < X1 + 0.1 and Z0 - 0.1 <= z < Z1 + 0.1 and 0.9 <= y < FLOOR:
        edge = x < X0 or x >= X1 or z < Z0 or z >= Z1
        if y >= FLOOR - 0.1:
            if edge:
                return metal(BRASS)
            return paint(IRON_PLATE, 90, 140, 5)
        mortar = int(y / 0.1) % 3 == 0
        return stone((96, 92, 86) if mortar else FOOTING)
    return None


PARTS = (porthole, door_lantern, doorway_dressing, walls, dynamo,
         hanging_lamp, chimney, roof, pipes, ground_work)


def blotch(x, y, z, size, seed):
    """Smooth noise in [0, 1] with blotches about `size` metres across."""
    q = (x / size, y / size, z / size)
    i = [int(math.floor(v)) for v in q]
    f = [v - n for v, n in zip(q, i)]
    f = [t * t * (3 - 2 * t) for t in f]
    total = 0.0
    for c in range(8):
        o = ((c & 1), (c >> 1) & 1, (c >> 2) & 1)
        w = 1.0
        for a in range(3):
            w *= f[a] if o[a] else 1 - f[a]
        total += w * h3(i[0] + o[0] + 512, i[1] + o[1] + 512, i[2] + o[2] + 512, seed)
    return total


def lay_moss(layer):
    """Moss on what faces the sky outside: the roof most of all, then ledges,
    the footing, and trails down the gables below the roof edge."""
    for (i, j, k), cell in layer.cells.items():
        if cell["mat"] == GLOW:
            continue
        x, y, z = (((n + 0.5) * VOXEL - HALF) for n in (i, j, k))
        if X0 + WALL <= x < X1 - WALL and Z0 + WALL <= z < Z1 - WALL and y < EAVE + ROOF_RISE - 0.2:
            continue                                         # indoors
        n = 0.65 * blotch(x, y, z, 0.5, 71) + 0.35 * blotch(x, y, z, 0.17, 72)
        if (i, j + 1, k) not in layer.cells:
            edge = x > X1 - 0.45 or abs(z - ZC) < 0.35 or abs(z - ZC) > ROOF_HALF - 0.35
            need = (0.34 if edge else 0.46) if y > EAVE - 0.1 else 0.50
            if y > 1.0 and n > need:
                cell["tex"] = MOSS_TEX
        elif (x >= X1 or x < X0) and roof_y(z) - 0.55 < y and y > EAVE - 0.1:
            trail = blotch(x, 0.0, z, 0.22, 73)
            if roof_y(z) - y < (trail - 0.42) * 1.3:
                cell["tex"] = MOSS_TEX
        elif y < FLOOR - 0.2 and n > 0.62:
            cell["tex"] = MOSS_TEX


def moss_cards():
    """Tufts hanging from the roof edges and cushions lying on the roof, as
    (picture, base, axis, width, outward, openness, tint, flutter)."""
    rng = random.Random(77)
    out = []

    def tuft(base, axis, long, outward):
        n = math.sqrt(sum(a * a for a in axis)) or 1.0
        shade = rng.uniform(0.8, 1.15)
        long *= 0.62
        out.append(("leaves_olive", base, tuple(a / n * long for a in axis), long * 0.95,
                    outward, rng.uniform(0.75, 1.0),
                    (0.66 * shade, 0.58 * shade, 0.20 * shade), 0.004))

    # both gable edges: clumps with bare stretches between, none over the gauge
    for x, face in ((X1 + 0.19, 1.0), (X0 - 0.19, -1.0)):
        z = ZC - ROOF_HALF
        while z <= ZC + ROOF_HALF:
            thick = blotch(x, 0.0, z, 0.35, 74)
            if thick > 0.34:
                short = abs(z - ZC) < 0.4 and face > 0
                for _ in range(5 if thick > 0.55 else 3):
                    long = rng.uniform(0.10, 0.14) if short else rng.uniform(0.12, 0.2 + 0.35 * max(0.0, thick - 0.45))
                    tuft((x + face * rng.uniform(0.0, 0.08), roof_y(z) + rng.uniform(-0.1, 0.07),
                          z + rng.uniform(-0.06, 0.06)),
                         (face * 0.25, -1.0, rng.uniform(-0.35, 0.35)), long, (face, 0.5, 0.0))
            z += 0.075
    # the long eaves
    for side in (-1.0, 1.0):
        x = X0
        while x <= X1:
            for _ in range(3 if blotch(x, 0.0, side, 0.4, 75) > 0.45 else 0):
                tuft((x, roof_y(ZC + side * ROOF_HALF) + rng.uniform(0.02, 0.1),
                      ZC + side * (ROOF_HALF + 0.08)),
                     (rng.uniform(-0.3, 0.3), -1.0, side * 0.2), rng.uniform(0.14, 0.3), (0.0, 0.5, side))
            x += 0.09
    # cushions on the vault
    for _ in range(1300):
        x, z = rng.uniform(X0 - 0.1, X1 + 0.15), ZC + rng.uniform(-ROOF_HALF, ROOF_HALF) * 0.97
        near = x > X1 - 0.5
        if blotch(x, 0.0, z, 0.55, 76) > (0.40 if near else 0.55):
            base = (x, roof_y(z) + rng.uniform(0.0, 0.05), z)
            tuft(base, (rng.uniform(-1, 1), rng.uniform(0.05, 0.5), rng.uniform(-1, 1)),
                 rng.uniform(0.1, 0.2), (0.0, 1.0, (z - ZC) * 0.4))
    return out


def house():
    layer = Layer("isle_genhouse")
    lo, hi = (11.0, 0.9, -7.1), (17.6, 7.0, -2.5)
    first = [int(math.floor((v + HALF) / VOXEL)) for v in lo]
    last = [int(math.ceil((v + HALF) / VOXEL)) for v in hi]
    for i in range(first[0], last[0]):
        for j in range(first[1], last[1]):
            for k in range(first[2], last[2]):
                p = tuple((n + 0.5) * VOXEL - HALF for n in (i, j, k))
                for part in PARTS:
                    hit = part(p)
                    if hit:
                        mat, rgb, refl, rough, amp = hit
                        layer.put(i, j, k, mat, rgb, refl=refl, rough=rough, amp=amp, s=31)
                        break
    lay_moss(layer)
    return layer


# --------------------------------------------------------------- textures --
SIZE = 512


def noise(seed, cells):
    """Tiling value noise in [0, 1] with `cells` blotches across the tile."""
    g = np.random.default_rng(seed).random((cells, cells))
    t = np.arange(SIZE) * cells / SIZE
    i = t.astype(int)
    f = t - i
    f = f * f * (3 - 2 * f)
    j = (i + 1) % cells
    a = g[i][:, i] * (1 - f) + g[i][:, j] * f
    b = g[j][:, i] * (1 - f) + g[j][:, j] * f
    return a * (1 - f[:, None]) + b * f[:, None]


def metal_base(seed, rgb, blotch=0.22, grain=0.12, brushed=0.0):
    v = 1.0 + blotch * (noise(seed, 6) - 0.5) + grain * (noise(seed + 1, 96) - 0.5)
    if brushed:
        streak = np.random.default_rng(seed + 2).random(SIZE)
        v = v + brushed * (streak - 0.5)[:, None]
    return np.array(rgb, float)[None, None, :] * v[:, :, None]


def tint(img, rgb, mask):
    return img * (1 - mask[:, :, None]) + np.array(rgb, float)[None, None, :] * mask[:, :, None]


def to_image(a):
    return Image.fromarray(np.clip(a, 0, 255).astype(np.uint8), "RGB")


def rivet(d, x, y, r, body):
    d.ellipse([x - r, y - r + 3, x + r, y + r + 3], fill=(30, 20, 12))
    d.ellipse([x - r, y - r, x + r, y + r], fill=body)
    light = tuple(min(255, c + 70) for c in body)
    d.ellipse([x - r // 2 - 1, y - r // 2 - 1, x + 1, y + 1], fill=light)


def streaks(seed, across, down):
    """Tiling noise with `across` by `down` blotches: stretched, for runs."""
    g = np.random.default_rng(seed).random((down, across))

    def axis(cells):
        t = np.arange(SIZE) * cells / SIZE
        i = t.astype(int)
        f = t - i
        return i, (i + 1) % cells, f * f * (3 - 2 * f)

    i, j, f = axis(across)
    k, m, h = axis(down)
    a = g[k][:, i] * (1 - f) + g[k][:, j] * f
    b = g[m][:, i] * (1 - f) + g[m][:, j] * f
    return a * (1 - h[:, None]) + b * h[:, None]


def patches(seed, cells, over, hard=3.0, most=1.0):
    """A ragged mask: blotches of two sizes, where they rise above `over`."""
    n = 0.65 * noise(seed, cells) + 0.35 * noise(seed + 1, cells * 5)
    return np.clip((n - over) * hard, 0, most)


def rusted(seed, rgb, rust=0.5, blue=0.62, runs=None):
    """Old steel: the paint's grey-blue left in places, rust over the rest,
    darker pits, and runs of rust below every `runs` texels."""
    a = metal_base(seed, rgb, 0.34, 0.30)
    a = tint(a, (70, 76, 80), patches(seed + 3, 5, blue, 3.5, 0.75))
    a = tint(a, (122, 62, 28), patches(seed + 5, 7, rust, 3.2, 0.9))
    a = tint(a, (156, 90, 40), patches(seed + 7, 24, 0.66, 4.0, 0.6))
    a = tint(a, (34, 24, 18), patches(seed + 9, 40, 0.68, 4.0, 0.7))
    if runs:
        below = 1.0 - (np.arange(SIZE) % runs) / runs
        run = np.clip((streaks(seed + 11, 90, 4) - 0.52) * 3.0, 0, 1) * below[:, None] ** 1.5
        a = tint(a, (114, 54, 22), run * 0.9)
    return a


def mossed(a, seed, over, cells=6):
    """Moss lying on a picture, lighter at the tips of its cushions."""
    a = tint(a, (58, 70, 24), patches(seed, cells, over, 5.0, 0.95))
    tips = patches(seed, cells, over + 0.06, 5.0, 1.0) * patches(seed + 20, 64, 0.55, 5.0, 1.0)
    return tint(a, (112, 122, 40), tips)


def textures():
    """name -> image. Each tile covers the metres given in TEXTURE_BINDINGS."""
    out = {}
    # riveted steel plates, two across and two up
    im = to_image(mossed(rusted(1, (76, 64, 56), 0.52, 0.58, runs=256) * 0.86, 61, 0.70))
    d = ImageDraw.Draw(im)
    for k in (0, 256, 512):
        d.rectangle([k - 5, 0, k + 4, SIZE], fill=(32, 22, 16))
        d.rectangle([0, k - 5, SIZE, k + 4], fill=(32, 22, 16))
        d.line([k + 7, 0, k + 7, SIZE], fill=(124, 72, 40), width=2)
        d.line([0, k + 7, SIZE, k + 7], fill=(124, 72, 40), width=2)
    for k in (0, 256, 512):
        for t in range(32, SIZE, 64):
            for x, y in ((k - 24, t), (k + 24, t), (t, k - 24), (t, k + 24)):
                rivet(d, x, y, 9, (132, 82, 50))
    out["isle_steam_plate"] = im
    # the frame: posts, bands and jambs, rusted right through
    out["isle_steam_brass"] = to_image(mossed(rusted(11, (90, 56, 38), 0.44, 0.64) * 0.8, 63, 0.72))
    out["isle_steam_iron"] = to_image(rusted(21, (62, 52, 46), 0.55, 0.66))
    out["isle_steam_copper"] = to_image(rusted(31, (100, 58, 38), 0.52, 0.60, runs=512) * 0.85)
    # roof sheets: rust under thick moss, with standing seams down the vault
    im = to_image(rusted(41, (84, 60, 44), 0.46, 0.64, runs=512))
    d = ImageDraw.Draw(im)
    for k in range(0, SIZE + 1, 128):
        d.rectangle([k - 7, 0, k + 1, SIZE], fill=(40, 28, 20))
        d.rectangle([k + 1, 0, k + 7, SIZE], fill=(130, 80, 46))
    out["isle_steam_roof"] = to_image(mossed(np.array(im, float), 65, 0.56))
    # chequer plate
    im = to_image(rusted(51, (68, 60, 52), 0.54, 0.66))
    d = ImageDraw.Draw(im)
    for gy in range(8):
        for gx in range(8):
            cx, cy = gx * 64 + 32, gy * 64 + 32
            dx, dy = (22, 7) if (gx + gy) % 2 else (7, 22)
            d.ellipse([cx - dx, cy - dy + 3, cx + dx, cy + dy + 3], fill=(32, 24, 20))
            d.ellipse([cx - dx, cy - dy, cx + dx, cy + dy], fill=(108, 88, 70))
    out["isle_steam_floor"] = im
    return out


TEXTURE_BINDINGS = [(M_PLATE, "isle_steam_plate", 1.2), (M_BRASS, "isle_steam_brass", 0.8),
                    (M_IRON, "isle_steam_iron", 0.9), (M_COPPER, "isle_steam_copper", 0.8),
                    (M_ROOF, "isle_steam_roof", 1.6), (M_FLOOR, "isle_steam_floor", 0.8)]


# ---------------------------------------------------------- micro objects --
DOOR_VOXEL = 0.02
# Both door files fill the same box, so one manifest position serves both.
DOOR_LO = (13.50, 2.68, -5.70)
DOOR_HI = (14.66, 4.80, -4.54)
DOOR_THICK = 0.16                       # thick enough to stop the player


def door_colour(u, v):
    """The leaf seen face on: u metres from the hinge, v above the floor."""
    width, height = DOOR_Z1 - DOOR_Z0, DOOR_TOP - FLOOR
    edge = min(u, width - u, v, height - v)
    if edge < 0.09:
        stud = (u % 0.16 < 0.05 and v % 0.16 < 0.05) and 0.02 < edge < 0.07
        return BRASS_LIGHT if stud else IRON
    for band in (0.45, 1.55):
        if abs(v - band) < 0.06:
            return BRASS_LIGHT if u % 0.14 < 0.04 and abs(v - band) < 0.02 else BRASS
    wheel = math.hypot(u - width * 0.5, v - 1.06)
    if 0.17 <= wheel < 0.24 or (wheel < 0.17 and (abs(u - width * 0.5) < 0.025 or
                                                  abs(v - 1.06) < 0.025)) or wheel < 0.06:
        return BRASS_LIGHT
    if abs(u - 0.80) < 0.07 and abs(v - 0.80) < 0.10:       # keyhole plate
        slot = math.hypot(u - 0.80, v - 0.83) < 0.028 or (abs(u - 0.80) < 0.012 and 0.75 < v < 0.83)
        return IRON_DARK if slot else BRASS
    return BRONZE if int((u + 0.02) / 0.22) % 2 else (82, 64, 52)


def weathered(rgb, a, b, size, seed=81):
    """`rgb` with rust blooms and dark pits, for the plain-coloured parts."""
    n = 0.7 * blotch(a, b, 0.0, size, seed) + 0.3 * blotch(a, b, 0.0, size * 0.28, seed + 1)
    if n > 0.6:
        return tuple(int(c + (r - c) * min(1.0, (n - 0.6) * 6)) for c, r in zip(rgb, (128, 66, 28)))
    if n < 0.38:
        return tuple(int(c * (1.0 - min(0.4, (0.38 - n) * 3))) for c in rgb)
    return rgb


def door(opened):
    c = Cells(DOOR_VOXEL)

    def index(v):
        return int(round(v / DOOR_VOXEL))

    n = [index(DOOR_HI[a]) - index(DOOR_LO[a]) for a in range(3)]
    for i in range(n[0]):
        for j in range(n[1]):
            for k in range(n[2]):
                x, y, z = (DOOR_LO[a] + (m + 0.5) * DOOR_VOXEL for a, m in enumerate((i, j, k)))
                v = y - FLOOR
                if not 0.0 <= v < DOOR_TOP - FLOOR:
                    continue
                if opened:   # swung into the room, hinged on the north jamb
                    u = (X1 - WALL) - x
                    if not (0.0 <= u < 1.0 and DOOR_Z1 <= z < DOOR_Z1 + DOOR_THICK):
                        continue
                else:
                    u = DOOR_Z1 - z
                    if not (0.0 <= u < 1.0 and X1 - WALL <= x < X1 - WALL + DOOR_THICK):
                        continue
                rgb = door_colour(u, v)
                if rgb != BRASS_LIGHT:          # the wheel stays easy to read
                    rgb = weathered(rgb, u, v, 0.16)
                c.put(i, j, k, PLAIN, rgb, 5, 5)
    # anchors in the floor and the jamb keep both files on the same origin
    c.put(0, 0, 0, PLAIN, IRON, 0)
    c.put(n[0] - 1, n[1] - 1, n[2] - 1, PLAIN, IRON, 0)
    return c


def wheel(voxel, radius, thick, teeth, spokes, axis, rim, body, hub):
    """A cog or flywheel about the origin, its axle along `axis` (0 = x, 2 = z)."""
    c = Cells(voxel)
    half = int(math.ceil((radius + 0.01) / voxel))
    deep = int(round(thick / voxel / 2))
    for a in range(-half, half):
        for b in range(-half, half):
            u, v = (a + 0.5) * voxel, (b + 0.5) * voxel
            r, ang = math.hypot(u, v), math.atan2(v, u)
            outer = radius
            if teeth:
                outer = radius if math.cos(ang * teeth) > 0.05 else radius * 0.86
            ring_in = radius * (0.64 if teeth else 0.80)
            spoke = r < ring_in and abs(math.sin((ang * spokes) / 2.0)) * r < 0.022 * spokes / 2
            if ring_in <= r <= outer:
                rgb, d = rim, deep
            elif r < radius * 0.2:
                rgb, d = (hub if r > radius * 0.07 else IRON_DARK), deep + 1
            elif spoke:
                rgb, d = body, max(1, deep - 1)
            else:
                continue
            rgb = weathered(rgb, u, v, 0.14, 83)
            for w in range(-d, d):
                cell = (w, b, a) if axis == 0 else (a, b, w)
                c.put(*cell, PLAIN, rgb, 6, 17)
    return c


def gauge():
    """The pressure gauge in the east gable, facing the door side (+x)."""
    c = Cells(0.008)
    radius, needle = 0.27, 2.5
    half = int(radius / c.voxel) + 1
    for a in range(-half, half):
        for b in range(-half, half):
            u, v = (a + 0.5) * c.voxel, (b + 0.5) * c.voxel       # z, y
            r, ang = math.hypot(u, v), math.atan2(v, u)
            if r > radius:
                continue
            front, rgb = 4, DIAL
            if r > 0.215:
                stud = math.cos(ang * 12) > 0.93 and 0.232 < r < 0.252
                front, rgb = (7 if r < 0.255 or stud else 5), (KEY_BRASS if stud else GAUGE_RIM)
            elif r > 0.165 and math.cos(ang * 16) > 0.9:
                rgb = IRON_DARK
            along = u * math.cos(needle) + v * math.sin(needle)
            across = abs(-u * math.sin(needle) + v * math.cos(needle))
            if -0.04 < along < 0.18 and across < 0.012 and r <= 0.215:
                front, rgb = 5, NEEDLE
            if r < 0.03:
                front, rgb = 6, IRON_DARK
            for w in range(0, front):
                c.put(w, b, a, PLAIN, rgb, 3, 23)
    return c


def key():
    """A brass key lying flat, a cogwheel for its bow."""
    c = Cells(0.006)

    def bow(p):
        r, ang = math.hypot(p[0] + 0.075, p[2]), math.atan2(p[2], p[0] + 0.075)
        outer = 0.052 if math.cos(ang * 10) > 0 else 0.043
        spoke = r < 0.03 and min(abs(p[0] + 0.075), abs(p[2])) < 0.006
        return (0.026 <= r <= outer or spoke) and 0.0 <= p[1] < 0.022

    c.fill((-0.14, 0.0, -0.06), (-0.01, 0.022, 0.06), bow, PLAIN, KEY_BRASS_LIGHT, 8, 3)
    c.limb((-0.035, 0.011, 0.0), (0.105, 0.011, 0.0), 0.0105, 0.0105, PLAIN, KEY_BRASS, 8, 4)
    for x0, depth in ((0.060, 0.040), (0.088, 0.052)):
        c.fill((x0, 0.002, 0.0), (x0 + 0.018, 0.020, depth),
               lambda p: True, PLAIN, KEY_BRASS_LIGHT, 8, 5)
    c.limb((-0.012, 0.011, 0.0), (0.0, 0.011, 0.0), 0.018, 0.018, PLAIN, KEY_BRASS, 6, 6)
    return c


MICRO = {
    "isle_genhouse_door": lambda: door(True),
    "isle_genhouse_door_closed": lambda: door(False),
    "isle_genhouse_gear": lambda: wheel(0.01, 0.55, 0.10, 14, 6, 2, BRASS, IRON, BRASS_LIGHT),
    "isle_genhouse_flywheel": lambda: wheel(0.008, 0.40, 0.08, 0, 6, 0, IRON_PLATE, BRASS, BRASS_LIGHT),
    "isle_genhouse_gauge": gauge,
    "isle_genkey": key,
}


def positions():
    """Manifest positions (min corners) of the micro layers, for world.json."""
    gear, fly = MICRO["isle_genhouse_gear"](), MICRO["isle_genhouse_flywheel"]()

    def corner(centre, obj):
        return [round(centre[a] - obj.size()[a] / 2, 3) for a in range(3)]

    size = MICRO["isle_genhouse_gauge"]().size()
    return {"isle_genhouse_gauge": [round(GAUGE_AT[0], 3), round(GAUGE_AT[1] - size[1] / 2, 3), round(GAUGE_AT[2] - size[2] / 2, 3)],
            "isle_genhouse_door": [DOOR_LO[a] for a in range(3)],
            "isle_genhouse_gear": corner(GEAR_AT, gear),
            "isle_genhouse_flywheel": corner(FLYWHEEL_AT, fly)}


if __name__ == "__main__":
    for name, image in textures().items():
        image.save(os.path.join(SCENERY, "textures", name + ".png"), optimize=True)
        print("texture", name)
    house().write()
    for name, make in MICRO.items():
        make().write(name)
    for name, pos in positions().items():
        print(name, "pos", pos)
