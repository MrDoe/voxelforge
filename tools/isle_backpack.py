#!/usr/bin/env python3
"""Author the castaway's rucksack (the "backpack" prop of game.json).

    python3 tools/isle_backpack.py

Writes scenery/LighthouseIsle/micro/isle_backpack.vxw with build/vf_microvox.
A canvas pack with a leather base and straps, a buckled top flap, three
pockets, a rolled blanket on top and the spade strapped to one side.

Local axes: x across, y up from the base, z depth; the front faces -Z.
"""
import math

from isle_micro import PLAIN, Cells

VOXEL = 0.005

CANVAS = (114, 106, 66)
FLAP = (96, 90, 56)
POCKET = (122, 113, 72)
SEAM = (72, 66, 42)
THREAD = (182, 162, 116)
LEATHER = (112, 68, 36)
LEATHER_DARK = (70, 43, 25)
BRASS = (160, 118, 46)
BLANKET = (150, 62, 40)
STRIPE = (206, 186, 146)
WOOD = (154, 108, 62)
STEEL = (96, 90, 82)
STEEL_EDGE = (150, 140, 126)
MUD = (96, 74, 48)


def clamp(v, lo=0.0, hi=1.0):
    return max(lo, min(hi, v))


def hash01(i, j, k):
    h = (i * 374761393 + j * 668265263 + k * 1274126177) & 0xFFFFFFFF
    h = ((h ^ (h >> 13)) * 1103515245) & 0xFFFFFFFF
    return ((h >> 16) & 0xFFFF) / 65535.0


def noise(p, scale):
    """Smooth value noise in [-1, 1]: the blotches of used cloth."""
    q = [c / scale for c in p]
    base = [math.floor(c) for c in q]
    t = [(c - b) * (c - b) * (3 - 2 * (c - b)) for c, b in zip(q, base)]
    total = 0.0
    for corner in range(8):
        off = [(corner >> a) & 1 for a in range(3)]
        w = 1.0
        for a in range(3):
            w *= t[a] if off[a] else 1.0 - t[a]
        total += w * hash01(*[base[a] + off[a] for a in range(3)])
    return total * 2.0 - 1.0


def round_box(p, centre, half, r):
    """Signed distance to a box with rounded edges."""
    q = [abs(p[a] - centre[a]) - (half[a] - r) for a in range(3)]
    outside = math.sqrt(sum(max(c, 0.0) ** 2 for c in q))
    return outside + min(max(q), 0.0) - r


# ------------------------------------------------------------------ shapes --
def body(p):
    x, y, z = p
    t = clamp(y / 0.33)
    sag = math.exp(-((y - 0.085) / 0.075) ** 2)  # a loaded pack bellies low down
    a = 0.150 - 0.022 * t + 0.008 * sag
    c = 0.086 - 0.016 * t + 0.008 * sag
    d = round_box(p, (0.0, 0.170, 0.0), (a, 0.170, c), 0.052)
    return d + 0.0011 * math.sin(x * 92 + 2.2 * math.sin(y * 55)) * math.sin(y * 74 + z * 43)


FRONT_POCKET = ((0.0, 0.090, -0.098), (0.090, 0.064, 0.036), 0.028)


def front_pocket(p):
    d = round_box(p, *FRONT_POCKET)
    return d + 0.0008 * math.sin(p[0] * 120) * math.sin(p[1] * 95)


def side_pocket(p, s):
    return round_box(p, (s * 0.156, 0.092, 0.004), (0.036, 0.070, 0.054), 0.028)


def flap_edge(x, z):
    """Height of the top flap's hem: a curve low at the front, high elsewhere."""
    front = clamp((-z - 0.01) / 0.045)
    low = 0.200 + 0.050 * min(1.0, (abs(x) / 0.125) ** 3)
    return 0.285 + (low - 0.285) * front


def cloth(p, i, j, k, rgb, blotch=9.0):
    """Weave, wear and dirt on a fabric or leather colour."""
    n = blotch * noise(p, 0.028) + 4.0 * noise(p, 0.011)
    weave = -4.0 if (i + j + k) % 2 else 2.0
    c = [v + n + weave for v in rgb]
    y = p[1]
    if y < 0.085:  # grime creeping up from the ground
        m = (1.0 - y / 0.085) * clamp(0.45 + 0.8 * noise(p, 0.02))
        c = [v * (1 - 0.55 * m) + mv * 0.55 * m for v, mv in zip(c, MUD)]
    if y > 0.27:  # bleached by the sun
        c = [v * (1.0 + 0.10 * clamp((y - 0.27) / 0.08)) for v in c]
    return tuple(int(clamp(v, 0, 255)) for v in c)


# ----------------------------------------------------------------- details --
def buckle(p, cx, cy, front):
    """A brass frame with a prong, lying just proud of the surface at `front`."""
    x, y, z = p
    if not (front - 0.010 <= z <= front + 0.002):
        return False
    dx, dy = abs(x - cx), abs(y - cy)
    if dx > 0.019 or dy > 0.016:
        return False
    frame = dx > 0.0115 or dy > 0.0085
    prong = dx < 0.0028 and -0.016 < y - cy < 0.006
    return frame or prong


def front_surface(fn, x, y, z0=-0.20):
    """The z at which a ray from the front first meets `fn`."""
    z = z0
    while z < 0.0:
        d = fn((x, y, z))
        if d <= 0.0:
            return z
        z += max(d * 0.6, 0.001)
    raise SystemExit("isle_backpack: no surface in front of (%.3f, %.3f)" % (x, y))


STRAP_X = 0.064
STRAP_FRONT = {s: front_surface(body, s * STRAP_X, 0.178) for s in (-1, 1)}
POCKET_FRONT = front_surface(front_pocket, 0.0, 0.108)


def seg_point(a, b, y, z):
    """Closest point parameter of (y, z) on segment a-b given as (x, y, z)."""
    vy, vz = b[1] - a[1], b[2] - a[2]
    t = clamp(((y - a[1]) * vy + (z - a[2]) * vz) / (vy * vy + vz * vz))
    return t


SHOULDER = [(0.052, 0.318, 0.052), (0.066, 0.292, 0.108), (0.088, 0.200, 0.122),
            (0.116, 0.092, 0.116), (0.130, 0.040, 0.078)]


def shoulder_strap(p):
    x, y, z = p
    for s in (-1, 1):
        for a, b in zip(SHOULDER, SHOULDER[1:]):
            t = seg_point(a, b, y, z)
            cx = s * (a[0] + (b[0] - a[0]) * t)
            dy = y - (a[1] + (b[1] - a[1]) * t)
            dz = z - (a[2] + (b[2] - a[2]) * t)
            if ((x - cx) / 0.021) ** 2 + (dy * dy + dz * dz) / 0.0085 ** 2 <= 1.0:
                return True, abs(x - cx)
    return False, 0.0


ROLL_Y, ROLL_Z, ROLL_RY, ROLL_RZ, ROLL_HALF = 0.386, 0.006, 0.047, 0.055, 0.188
SPADE_X = 0.208
SPADE_Z = -0.004


def spade(p):
    """The folding spade strapped to the right pocket: blade down, D-grip up."""
    x, y, z = p
    r = math.hypot(x - SPADE_X, z - SPADE_Z)
    if 0.118 <= y <= 0.404 and r <= 0.0095:
        return WOOD, 3.0
    if 0.102 <= y < 0.128 and r <= 0.0135:
        return STEEL, 5.0
    ring = math.hypot(x - SPADE_X, y - 0.424)  # grip, facing front
    if 0.013 <= ring <= 0.027 and abs(z - SPADE_Z) <= 0.008:
        return LEATHER_DARK if y > 0.436 else WOOD, 3.0
    if 0.006 <= y < 0.110 and abs(x - SPADE_X) <= 0.0055:
        half = 0.048 * min(1.0, 0.18 + (y - 0.006) / 0.050)
        if abs(z - SPADE_Z) <= half:
            worn = abs(z - SPADE_Z) > half - 0.008 or y < 0.018
            return STEEL_EDGE if worn else STEEL, 7.0
    return None


# ------------------------------------------------------------------- paint --
def sample(p, i, j, k):
    """(rgb, jitter) of the cell centred at p, or None for air."""
    x, y, z = p
    if y < 0.0:
        return None
    d = body(p)
    flap_zone = y > flap_edge(x, z)
    skin = 0.011 if flap_zone else 0.0  # thickness of the flap over the body

    # buckles sit on top of everything
    for s in (-1, 1):
        if buckle(p, s * STRAP_X, 0.178, STRAP_FRONT[s] - 0.011):
            return BRASS, 14.0
    if buckle(p, 0.0, 0.108, POCKET_FRONT - 0.011):
        return BRASS, 14.0

    tool = spade(p)
    if tool:
        return tool
    # loops that hold the spade against the pocket
    if 0.150 < x < 0.224 and (0.128 < y < 0.146 or 0.050 < y < 0.062):
        r = math.hypot(x - SPADE_X, z - SPADE_Z)
        bridge = x < SPADE_X and abs(z - SPADE_Z) < 0.011 and side_pocket(p, 1) > 0.0
        if (r <= 0.0165 and y > 0.1) or (bridge and y > 0.1):
            return cloth(p, i, j, k, LEATHER, 7), 3.0

    # the rolled blanket, strapped across the top
    roll = math.hypot((y - ROLL_Y) / ROLL_RY, (z - ROLL_Z) / ROLL_RZ)
    roll += 0.035 * noise(p, 0.022)
    if abs(abs(x) - 0.078) < 0.0125 and 0.97 < roll <= 1.17:
        return cloth(p, i, j, k, LEATHER, 7), 3.0
    if abs(x) <= ROLL_HALF and roll <= 1.0:
        if abs(x) > ROLL_HALF - 0.010:  # the ends show the spiral of the roll
            turn = (roll * 3.6 + math.atan2(y - ROLL_Y, z - ROLL_Z) / (2 * math.pi)) % 1.0
            rgb = BLANKET if turn > 0.30 else (88, 34, 22)
        elif 0.118 < abs(x) < 0.134 or 0.146 < abs(x) < 0.153:
            rgb = STRIPE
        else:
            rgb = BLANKET
            if roll > 0.90 and -0.020 < z - ROLL_Z < -0.013 and y < ROLL_Y:
                rgb = (104, 40, 26)  # the blanket's loose edge
        return cloth(p, i, j, k, rgb, 11), 6.0

    # the two flap straps running down the front into the buckles
    for s in (-1, 1):
        off = abs(x - s * STRAP_X)
        if off < 0.0135 and z < 0.012 and 0.118 < y and skin < d <= skin + 0.0065:
            rgb = LEATHER_DARK if off > 0.0095 else LEATHER
            if off < 0.003 and y < 0.160 and int(y / 0.011) % 2 == 0:
                rgb = (34, 22, 14)  # tongue holes
            return cloth(p, i, j, k, rgb, 8), 3.0

    # flap
    if flap_zone and -0.004 < d <= 0.011:
        hem = y - flap_edge(x, z)
        if hem < 0.011:
            return cloth(p, i, j, k, LEATHER_DARK, 7), 3.0
        if 0.015 < hem < 0.020 and int((x + z) / 0.009) % 2 == 0 and d > 0.004:
            return THREAD, 8.0
        return cloth(p, i, j, k, FLAP), 5.0

    # front pocket, with its own small flap and strap
    dp = front_pocket(p)
    lid = y > 0.116 + 0.014 * (x / 0.090) ** 2 and y < 0.165
    cover = 0.007 if lid else 0.0
    if abs(x) < 0.0095 and 0.082 < y < 0.152 and z < -0.09 and cover < dp <= cover + 0.0055:
        return cloth(p, i, j, k, LEATHER, 7), 3.0
    if lid and dp <= 0.007 and d > skin:
        if y - (0.116 + 0.014 * (x / 0.090) ** 2) < 0.007:
            return cloth(p, i, j, k, LEATHER_DARK, 6), 3.0
        return cloth(p, i, j, k, FLAP), 5.0
    if dp <= 0.0 and d > 0.0:
        edge = abs(abs(x) - 0.068)
        if edge < 0.0030 and z < -0.105:
            return cloth(p, i, j, k, SEAM, 5), 3.0
        if 0.0050 < edge < 0.0090 and z < -0.105 and int(y / 0.008) % 2 == 0:
            return THREAD, 8.0
        return cloth(p, i, j, k, POCKET), 5.0

    # side pockets
    for s in (-1, 1):
        ds = side_pocket(p, s)
        lid = 0.118 < y < 0.168
        if ds <= (0.0065 if lid else 0.0) and d > 0.0:
            if lid:
                tab = abs(z - 0.004) < 0.009 and ds > 0.0
                rgb = LEATHER if tab else (LEATHER_DARK if y < 0.126 else FLAP)
            else:
                rgb = POCKET
            return cloth(p, i, j, k, rgb, 7), 4.0
        if lid and abs(z - 0.004) < 0.009 and 0.0065 < ds <= 0.0105 and d > 0.0:
            return cloth(p, i, j, k, LEATHER, 6), 3.0

    strap, off = shoulder_strap(p)
    if strap and d > 0.0:
        return cloth(p, i, j, k, LEATHER_DARK if off > 0.016 else (88, 70, 46), 6), 3.0

    # carrying loop behind the blanket
    loop = math.hypot(x / 1.35, y - 0.328)
    if 0.024 <= loop <= 0.034 and y > 0.328 and 0.050 < z < 0.064:
        return cloth(p, i, j, k, LEATHER, 6), 3.0

    # body: leather base, stitched welt, canvas with side seams
    if y < 0.056 and d <= 0.0032:
        if y > 0.047:
            thread = int((x + z) / 0.008) % 2 == 0 and y < 0.052 and d > -0.002
            return (THREAD if thread else cloth(p, i, j, k, LEATHER_DARK, 8)), 4.0
        return cloth(p, i, j, k, LEATHER, 12), 4.0
    if d <= 0.0:
        seam = abs(abs(x) - 0.108)
        if seam < 0.0030 and abs(z) > 0.04:
            return cloth(p, i, j, k, SEAM, 5), 3.0
        if 0.0050 < seam < 0.0090 and abs(z) > 0.04 and int(y / 0.008) % 2 == 0:
            return THREAD, 8.0
        return cloth(p, i, j, k, CANVAS), 5.0
    return None


def hollow(cells, depth=3):
    """Drop the cells buried more than `depth` deep: they are never seen."""
    faces = ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1))
    inner = set(cells)
    for _ in range(depth):
        inner = {c for c in inner
                 if all((c[0] + f[0], c[1] + f[1], c[2] + f[2]) in inner for f in faces)}
    for c in inner:
        del cells[c]


def rucksack():
    pack = Cells(VOXEL)
    lo, hi = (-0.215, 0.0, -0.160), (0.245, 0.455, 0.140)
    for i in range(math.floor(lo[0] / VOXEL), math.ceil(hi[0] / VOXEL)):
        for j in range(math.floor(lo[1] / VOXEL), math.ceil(hi[1] / VOXEL)):
            for k in range(math.floor(lo[2] / VOXEL), math.ceil(hi[2] / VOXEL)):
                p = ((i + 0.5) * VOXEL, (j + 0.5) * VOXEL, (k + 0.5) * VOXEL)
                hit = sample(p, i, j, k)
                if hit:
                    pack.put(i, j, k, PLAIN, hit[0], int(hit[1]))
    hollow(pack.cells)
    return pack


if __name__ == "__main__":
    rucksack().write("isle_backpack")
