#!/usr/bin/env python3
"""Author LighthouseIsle's own micro-voxel objects.

    python3 tools/isle_micro.py [NAME ...]        (default: all)

Each object is written to scenery/LighthouseIsle/micro/NAME.vxw by
build/vf_microvox --cells. The manifest entries are not touched: positions and
behaviours are authored in world.json (objects) and game.json (props).

Objects that walk or fly face +Z.
"""
import argparse
import math
import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "build", "vf_microvox")

# palette ids: 6 wood (textured), 21 fleece (textured). A textured material
# ignores the cell colour, so painted parts use slot 24, which the isle leaves
# unbound. The goats' hair and the sheep's skin take their look from the
# textures bound to 31-34 (tools/isle_animal_textures.py); the manifest's
# "furMaterials" lists the hair slots, so those grow a coat in that texture.
WOOD, PLAIN, FLEECE = 6, 24, 21
GLOW = 10          # the one material every lamp glows with
TAN, CREAM, BROWN, SKIN = 31, 32, 33, 34


class Cells:
    """A sparse object on its own lattice, in metres."""

    def __init__(self, voxel):
        self.voxel = voxel
        self.cells = {}
        self.pattern = 0      # surface pattern of the cells put from now on (1..13)
        self.patterns = {}

    def put(self, i, j, k, mat, rgb, jitter=6, seed=0):
        h = (i * 73856093 ^ j * 19349663 ^ k * 83492791 ^ seed * 2654435761) & 0xFFFF
        d = int((h / 65535.0 - 0.5) * 2 * jitter)
        self.cells[(i, j, k)] = (mat, tuple(max(0, min(255, c + d)) for c in rgb))
        if self.pattern:
            self.patterns[(i, j, k)] = self.pattern
        else:
            self.patterns.pop((i, j, k), None)

    def fill(self, lo, hi, inside, mat, rgb, jitter=6, seed=0):
        """Every cell whose centre (metres) lies in the box and passes `inside`."""
        v = self.voxel
        for i in range(math.floor(lo[0] / v), math.ceil(hi[0] / v)):
            for j in range(math.floor(lo[1] / v), math.ceil(hi[1] / v)):
                for k in range(math.floor(lo[2] / v), math.ceil(hi[2] / v)):
                    p = ((i + 0.5) * v, (j + 0.5) * v, (k + 0.5) * v)
                    if inside(p):
                        self.put(i, j, k, mat, rgb, jitter, seed)

    def ball(self, c, r, mat, rgb, jitter=6, seed=0, bumps=0.0):
        """An ellipsoid with centre c and radii r, optionally lumpy."""
        def inside(p):
            q = sum(((p[a] - c[a]) / r[a]) ** 2 for a in range(3))
            lump = bumps * (math.sin(p[0] * 61) * math.sin(p[1] * 53) * math.sin(p[2] * 47))
            return q <= 1.0 + lump
        pad = 1.0 + abs(bumps)
        self.fill([c[a] - r[a] * pad for a in range(3)], [c[a] + r[a] * pad for a in range(3)],
                  inside, mat, rgb, jitter, seed)

    def limb(self, a, b, ra, rb, mat, rgb, jitter=6, seed=0):
        """A tapered capsule from a to b."""
        ab = [b[i] - a[i] for i in range(3)]
        n = sum(x * x for x in ab) or 1e-9

        def inside(p):
            t = max(0.0, min(1.0, sum((p[i] - a[i]) * ab[i] for i in range(3)) / n))
            r = ra + (rb - ra) * t
            return sum((p[i] - a[i] - ab[i] * t) ** 2 for i in range(3)) <= r * r
        r = max(ra, rb)
        self.fill([min(a[i], b[i]) - r for i in range(3)], [max(a[i], b[i]) + r for i in range(3)],
                  inside, mat, rgb, jitter, seed)

    def origin(self):
        return [min(k[a] for k in self.cells) for a in range(3)]

    def size(self):
        lo = self.origin()
        return [(max(k[a] for k in self.cells) - lo[a] + 1) * self.voxel for a in range(3)]

    def write(self, name):
        lo = self.origin()
        with tempfile.NamedTemporaryFile("w", suffix=".cells", delete=False) as f:
            for (i, j, k), (mat, rgb) in sorted(self.cells.items()):
                pattern = self.patterns.get((i, j, k), 0)
                f.write("%d %d %d %d %d %d %d%s\n"
                        % (i - lo[0], j - lo[1], k - lo[2], mat, *rgb,
                           " %d" % pattern if pattern else ""))
            path = f.name
        env = dict(os.environ, VF_SCENERY="LighthouseIsle")
        p = subprocess.run([TOOL, "--cells", path, "--voxel", str(self.voxel), "--out", name],
                           capture_output=True, text=True, cwd=ROOT, env=env, check=False)
        os.unlink(path)
        if p.returncode:
            raise SystemExit(p.stdout + p.stderr)
        print("%-24s %6d cells  %.2f x %.2f x %.2f m" % (name, len(self.cells), *self.size()))


# --------------------------------------------------------------- windmill --
# The wheel after its reference picture, which shows it broken: uneven blades of
# weathered painted sheet with red tips, each on an iron spar, a thin iron ring
# and a dark hub.
ROTOR_VOXEL = 0.011
ROTOR_REACH = 1.7                       # the blades' tips from the axle
ROTOR_BLADES = 10
BLADE_FOOT, FOOT_WIDTH, TIP_WIDTH = 0.27, 0.17, 0.68
RING = 1.0
# the broken wheel (before the cog is fitted) lacks four blades and has one
# snapped short; the blades reaching furthest stay, so that both wheels fill the
# same box and one manifest position serves both
LOST, SNAPPED, STUMP = (1, 4, 6, 9), 3, 0.9


def rotor(broken=False):
    """The wind wheel in the X-Y plane about (0, 0), facing -Z. Someone in front
    of it sees +x on the left."""
    c = Cells(ROTOR_VOXEL)
    v = ROTOR_VOXEL

    def put(x, y, z, rgb, jitter=6):
        c.put(int(math.floor(x / v)), int(math.floor(y / v)), int(math.floor(z / v)),
              PLAIN, rgb, jitter, 7)

    def grime(x, y, scale):
        return (math.sin(x * scale + math.sin(y * scale * 0.7) * 2.1) *
                math.sin(y * scale * 1.3 + math.sin(x * scale * 0.9) * 1.7))

    half = int(math.ceil(1.85 / v))
    frames = []
    for n in range(ROTOR_BLADES):
        if broken and n in LOST:
            continue
        a = n * math.tau / ROTOR_BLADES
        frames.append(((math.cos(a), math.sin(a)),
                       STUMP if broken and n == SNAPPED else ROTOR_REACH))
    for i in range(-half, half):
        for j in range(-half, half):
            x, y = (i + 0.5) * v, (j + 0.5) * v
            for (ux, uy), tip in frames:
                along = x * ux + y * uy
                across = -x * uy + y * ux
                if not BLADE_FOOT <= along <= tip:
                    continue
                w = (FOOT_WIDTH + (TIP_WIDTH - FOOT_WIDTH) * (along - BLADE_FOOT) / (ROTOR_REACH - BLADE_FOOT)) / 2
                if abs(across) > w:
                    continue
                if along > tip - 0.045 * (1 + grime(x, y, 31)) and abs(across) > w * 0.55:
                    continue                            # a battered end
                rib = math.cos(across / 0.052 * math.pi)  # corrugation
                z = 0.30 * across + 0.006 * rib          # each blade is pitched
                red = along > ROTOR_REACH - 0.3
                rgb = [112, 36, 34] if red else [152, 154, 156]
                shade = 14 * rib
                if grime(x, y, 11) > 0.68 or grime(x, y, 43) > 0.86:
                    rgb = [108, 88, 74] if not red else [80, 38, 32]
                elif grime(x + 3, y, 5) > 0.3:
                    shade -= 22                          # dull patches
                if abs(across) > w - 0.018 or along < BLADE_FOOT + 0.03:
                    rgb = [104, 76, 58]                  # rusted edges
                rgb = tuple(max(0, min(255, int(k + shade))) for k in rgb)
                for d in (0, 1):
                    put(x, y, z + (d - 0.5) * v, rgb)
    # the iron spar under each blade, out to its tip
    for (ux, uy), tip in frames:
        for k in range(int(0.1 / (v * 0.7)), int((tip - 0.04) / (v * 0.7))):
            t = k * v * 0.7
            for e in (-1, 0, 1):
                for d in (2, 3):
                    put(ux * t - uy * e * v, uy * t + ux * e * v, d * v, (78, 54, 40))
    # the ring behind the blades
    steps = int(math.tau * RING / (v * 0.6))
    for k in range(steps):
        a = k / steps * math.tau
        for dr in (-1.5, -0.5, 0.5, 1.5):
            for d in (3, 4, 5, 6):
                if abs(dr) > 1 and d in (3, 6):
                    continue
                put(math.cos(a) * (RING + dr * v), math.sin(a) * (RING + dr * v), d * v,
                    (74, 56, 46))
    # the hub: a dished iron plate with a boss and its bolts
    for i in range(-18, 19):
        for j in range(-18, 19):
            x, y = (i + 0.5) * v, (j + 0.5) * v
            r = math.hypot(x, y)
            if r > 0.18:
                continue
            bolt = 0.11 < r < 0.15 and math.cos(math.atan2(y, x) * 8) > 0.8
            front = -9 if r < 0.06 else -6 if bolt else -4
            rgb = (46, 38, 34) if r < 0.035 else (108, 74, 52) if r > 0.15 or bolt else (70, 54, 44)
            for d in range(front, 6):
                put(x, y, d * v, rgb)
    return c


def cog():
    """The missing drive cog, lying flat: eight teeth and a square bore."""
    c = Cells(0.012)

    def inside(p):
        r = math.hypot(p[0], p[2])
        a = math.atan2(p[2], p[0])
        tooth = 0.30 if math.cos(a * 8) > 0.25 else 0.235
        bore = max(abs(p[0]), abs(p[2])) < 0.055
        hub = r < 0.10
        spoke = abs(math.sin(a * 2)) * r < 0.03
        return r <= tooth and not bore and (r >= 0.17 or hub or spoke)

    c.fill([-0.31, 0.0, -0.31], [0.31, 0.072, 0.31], inside, PLAIN, (146, 92, 52), 18, 6)
    return c


def pickaxe():
    """A pickaxe lying flat: a wooden haft and a curved iron head."""
    c = Cells(0.012)
    c.limb((-0.36, 0.024, 0.0), (0.30, 0.024, 0.0), 0.022, 0.024, PLAIN, (118, 80, 46), 10, 1)
    c.limb((0.28, 0.028, 0.0), (0.34, 0.028, 0.0), 0.034, 0.034, PLAIN, (70, 66, 66), 6, 2)
    for side in (-1.0, 1.0):
        c.limb((0.34, 0.028, 0.0), (0.325, 0.028, side * 0.13), 0.030, 0.020, PLAIN,
               (96, 94, 98), 8, 3)
        c.limb((0.325, 0.028, side * 0.13), (0.275, 0.028, side * 0.24), 0.020, 0.008, PLAIN,
               (122, 120, 124), 8, 4)
    return c


def bottle():
    """A stoppered green glass bottle, standing."""
    c = Cells(0.006)
    c.limb((0.0, 0.006, 0.0), (0.0, 0.15, 0.0), 0.045, 0.045, PLAIN, (62, 120, 88), 8, 1)
    c.limb((0.0, 0.15, 0.0), (0.0, 0.19, 0.0), 0.042, 0.018, PLAIN, (74, 136, 100), 8, 2)
    c.limb((0.0, 0.19, 0.0), (0.0, 0.235, 0.0), 0.016, 0.016, PLAIN, (86, 150, 112), 6, 3)
    c.limb((0.0, 0.235, 0.0), (0.0, 0.258, 0.0), 0.019, 0.019, PLAIN, (150, 112, 70), 6, 4)
    return c


def coconuts():
    """A cluster of nuts hanging around a palm's trunk, under its crown."""
    c = Cells(0.012)
    for k, drop in ((0, 0.0), (1, -0.03), (2, 0.02), (3, -0.01), (4, 0.01)):
        a = k * 1.2566
        at = (math.cos(a) * 0.27, 0.13 + drop, math.sin(a) * 0.27)
        c.ball(at, (0.11, 0.125, 0.11), PLAIN, (104, 84, 42) if k % 2 else (84, 96, 40), 12, k)
        c.limb(at, (math.cos(a) * 0.1, 0.27, math.sin(a) * 0.1), 0.018, 0.018, PLAIN,
               (96, 92, 40), 8, k + 9)
    return c


def rope():
    """A coil of hemp rope lying on the ground: two layers of loops and a loose end."""
    c = Cells(0.004)
    hemp, dark = (206, 176, 114), (168, 138, 84)
    seg = 40
    for layer, (loops, r0) in enumerate(((3, 0.085), (2, 0.105))):
        for k in range(loops):
            r = r0 + 0.028 * k - 0.012 * layer
            y = 0.012 + 0.020 * layer
            for i in range(seg):
                a0, a1 = i * math.tau / seg, (i + 1) * math.tau / seg
                c.limb((r * math.cos(a0), y, r * math.sin(a0)),
                       (r * math.cos(a1), y, r * math.sin(a1)), 0.0125, 0.0125, PLAIN,
                       hemp if (i + k) % 3 else dark, 10, 20 + layer * 7 + k)
    # the loose end trails out of the coil
    c.limb((0.19, 0.0125, 0.0), (0.30, 0.0125, 0.05), 0.0125, 0.0125, PLAIN, hemp, 10, 51)
    c.limb((0.30, 0.0125, 0.05), (0.40, 0.0125, 0.03), 0.0125, 0.0100, PLAIN, dark, 10, 52)
    return c


def axe():
    """A felling axe lying flat: a long wooden haft and a broad iron head."""
    c = Cells(0.007)
    c.limb((-0.34, 0.02, 0.0), (0.30, 0.02, 0.0), 0.017, 0.021, PLAIN, (150, 106, 62), 10, 1)
    c.limb((-0.36, 0.02, 0.0), (-0.32, 0.02, 0.0), 0.022, 0.022, PLAIN, (96, 66, 38), 8, 2)

    def blade(p):                              # a wedge that widens towards the cutting edge
        edge = (p[0] - 0.23) / 0.10
        return abs(p[2]) <= 0.02 + 0.09 * edge and abs(p[1] - 0.02) <= 0.026 - 0.012 * edge

    c.fill([0.23, 0.0, -0.12], [0.33, 0.05, 0.12], blade, PLAIN, (92, 92, 98), 8, 3)
    c.fill([0.20, 0.0, -0.035], [0.25, 0.05, 0.035],
           lambda p: abs(p[1] - 0.02) <= 0.03, PLAIN, (66, 64, 66), 6, 4)   # the eye
    return c


def chopblock():
    """A chopping block: a thick stump, its top worn pale, with split logs and chips."""
    c = Cells(0.012)
    bark, wood = (88, 60, 36), (192, 158, 104)

    def drum(cx, cz, r, h, base=0.0):
        def inside(p):
            lean = 1.0 + 0.05 * math.sin(p[1] * 18 + cx * 9)
            return math.hypot(p[0] - cx, p[2] - cz) <= r * lean
        c.fill([cx - r * 1.1, base, cz - r * 1.1], [cx + r * 1.1, h, cz + r * 1.1], inside,
               PLAIN, bark, 12, 5)
        # the pale, worn top with rings
        c.fill([cx - r, h - 0.06, cz - r], [cx + r, h, cz + r],
               lambda p: math.hypot(p[0] - cx, p[2] - cz) <= r * 0.94 and
               (int(math.hypot(p[0] - cx, p[2] - cz) * 90) % 3 != 0 or p[1] < h - 0.03),
               PLAIN, wood, 10, 6)

    drum(0.0, 0.0, 0.22, 0.42)
    # a notch where the axe bites
    c.fill([-0.11, 0.36, -0.03], [0.11, 0.42, 0.03], lambda p: True, PLAIN, (96, 66, 40), 6, 7)
    # split logs on the ground beside it, and a few chips
    for k, (x, z, ang) in enumerate(((0.42, 0.10, 0.3), (0.40, -0.12, 2.9), (0.52, 0.0, 1.6))):
        dx, dz = math.cos(ang) * 0.15, math.sin(ang) * 0.15
        c.limb((x - dx, 0.055, z - dz), (x + dx, 0.055, z + dz), 0.055, 0.055, PLAIN,
               (150, 112, 70) if k % 2 else (172, 130, 84), 12, 10 + k)
        c.limb((x - dx, 0.055, z - dz), (x - dx * 0.97, 0.055, z - dz * 0.97), 0.056, 0.056,
               PLAIN, wood, 8, 14 + k)
    for k in range(7):
        a = 0.9 * k + 0.4
        c.ball((0.18 * math.cos(a) - 0.2, 0.012, 0.25 * math.sin(a) + 0.28), (0.03, 0.01, 0.015),
               PLAIN, wood, 10, 20 + k)
    return c


def corn():
    """A corn plant: a tall stalk with long leaves, a husked cob and a tassel."""
    c = Cells(0.008)
    stalk, leaf, husk, kernel = (118, 150, 62), (96, 142, 52), (150, 168, 84), (236, 192, 52)
    c.limb((0.0, 0.0, 0.0), (0.0, 0.62, 0.0), 0.028, 0.021, PLAIN, stalk, 8, 1)
    c.limb((0.0, 0.62, 0.0), (0.01, 1.12, 0.0), 0.021, 0.013, PLAIN, stalk, 8, 2)
    # long leaves arching out and drooping, one on each side of the stalk in turn
    for n, (y, ang, reach) in enumerate(((0.12, 0.2, 0.46), (0.26, 2.9, 0.50), (0.42, 1.5, 0.52),
                                         (0.56, 4.4, 0.50), (0.72, 0.3, 0.46), (0.86, 3.3, 0.40),
                                         (0.30, 5.3, 0.42), (0.64, 2.2, 0.40))):
        dx, dz = math.cos(ang), math.sin(ang)
        mid = (dx * reach * 0.55, y + 0.12, dz * reach * 0.55)
        tip = (dx * reach, y + 0.02, dz * reach)
        c.limb((0.0, y, 0.0), mid, 0.014, 0.022, PLAIN, leaf, 10, 3 + n)
        c.limb(mid, tip, 0.022, 0.007, PLAIN, leaf, 10, 12 + n)
    # the cob on a short shank, wrapped in husk leaves, its tip showing yellow
    base, top = (0.05, 0.60, 0.0), (0.075, 0.80, 0.0)
    c.limb((0.0, 0.58, 0.0), base, 0.011, 0.011, PLAIN, stalk, 8, 30)
    c.limb(base, top, 0.040, 0.034, PLAIN, kernel, 8, 31)
    for k in range(4):
        a = k * math.tau / 4 + 0.4
        c.limb((0.05 + 0.03 * math.cos(a), 0.60, 0.03 * math.sin(a)),
               (0.075 + 0.016 * math.cos(a), 0.75, 0.016 * math.sin(a)), 0.020, 0.012,
               PLAIN, husk, 8, 32 + k)
    # the tassel
    for k in range(5):
        a = k * math.tau / 5
        c.limb((0.01, 1.12, 0.0), (0.01 + 0.08 * math.cos(a), 1.19, 0.08 * math.sin(a)),
               0.006, 0.003, PLAIN, (190, 176, 96), 8, 40 + k)
    return c


# ---------------------------------------------------------------- held tools --
# The tools as the player holds them (game.json items' "held"): the grip at the
# bottom, the haft standing up the y axis, the working end on top and its edge or
# point towards +z, which the game turns to face away from the player. They are
# real size and have no manifest entry; the game poses them in front of the camera.

def hold_spade():
    """A folding spade: a wooden shaft with a grip, an iron blade at the end."""
    c = Cells(0.005)
    c.limb((0.0, 0.0, 0.0), (0.0, 0.62, 0.0), 0.017, 0.017, PLAIN, (146, 102, 60), 8, 1)
    c.limb((-0.045, 0.0, 0.0), (0.045, 0.0, 0.0), 0.019, 0.019, PLAIN, (110, 76, 44), 8, 2)
    c.fill([-0.085, 0.60, -0.011], [0.085, 0.92, 0.011],
           lambda p: abs(p[0]) <= 0.085 - 0.07 * max(0.0, p[1] - 0.82) / 0.10, PLAIN,
           (150, 152, 158), 8, 3)
    c.limb((0.0, 0.58, 0.0), (0.0, 0.70, 0.0), 0.022, 0.020, PLAIN, (86, 86, 92), 6, 4)
    return c


def hold_pick():
    """The keeper's pickaxe: a long haft, an iron head curved to a point each way."""
    c = Cells(0.005)
    c.limb((0.0, 0.0, 0.0), (0.0, 0.74, 0.0), 0.019, 0.021, PLAIN, (146, 102, 60), 8, 1)
    c.limb((0.0, -0.01, 0.0), (0.0, 0.03, 0.0), 0.024, 0.024, PLAIN, (100, 70, 40), 6, 2)
    c.limb((0.0, 0.76, 0.0), (0.0, 0.80, 0.0), 0.034, 0.034, PLAIN, (74, 72, 76), 6, 3)
    for side in (-1.0, 1.0):
        c.limb((0.0, 0.78, 0.0), (0.0, 0.775, side * 0.13), 0.026, 0.020, PLAIN, (104, 104, 110), 8, 4)
        c.limb((0.0, 0.775, side * 0.13), (0.0, 0.725, side * 0.23), 0.020, 0.007, PLAIN,
               (140, 140, 148), 8, 5)
    return c


def hold_axe():
    """A felling axe: a straight haft and a broad iron head, the edge forward."""
    c = Cells(0.005)
    c.limb((0.0, 0.0, 0.0), (0.0, 0.70, 0.0), 0.018, 0.021, PLAIN, (146, 102, 60), 8, 1)
    c.limb((0.0, -0.01, 0.0), (0.0, 0.03, 0.0), 0.023, 0.023, PLAIN, (100, 70, 40), 6, 2)

    def head(p):                               # a wedge widening towards the edge
        edge = max(0.0, p[2]) / 0.14
        return abs(p[1] - 0.66) <= 0.045 + 0.05 * edge and abs(p[0]) <= 0.026 - 0.016 * edge

    c.fill([-0.03, 0.55, -0.045], [0.03, 0.78, 0.15], head, PLAIN, (130, 132, 140), 8, 3)
    c.limb((0.0, 0.62, -0.03), (0.0, 0.70, -0.03), 0.026, 0.026, PLAIN, (74, 72, 76), 6, 4)
    return c


def hold_torch():
    """A torch: a stick with a tarred bundle and a flame (colour only, no glow)."""
    c = Cells(0.005)
    c.limb((0.0, 0.0, 0.0), (0.0, 0.46, 0.0), 0.019, 0.021, PLAIN, (120, 84, 50), 8, 1)
    c.limb((0.0, 0.44, 0.0), (0.0, 0.58, 0.0), 0.034, 0.040, PLAIN, (50, 38, 32), 6, 2)
    for k, (dx, dz, h) in enumerate(((0.0, 0.0, 0.20), (0.02, 0.0, 0.12), (-0.02, 0.01, 0.13),
                                     (0.0, -0.02, 0.11), (0.01, 0.02, 0.10))):
        c.limb((dx * 0.5, 0.56, dz * 0.5), (dx, 0.56 + h, dz), 0.034 - 0.004 * k, 0.008, PLAIN,
               (255, 170 - 18 * k, 40), 10, 5 + k)
    return c


def recipebook():
    """A cook's book lying shut: a red leather cover with gold lines, pale pages."""
    c = Cells(0.004)
    cover, pages, gold = (146, 38, 38), (232, 218, 184), (206, 164, 60)
    c.fill([-0.095, 0.0, -0.125], [0.095, 0.036, 0.125], lambda p: True, PLAIN, cover, 8, 1)
    c.fill([-0.087, 0.006, -0.12], [0.092, 0.030, 0.12], lambda p: True, PLAIN, pages, 5, 2)
    c.fill([-0.095, 0.0, -0.125], [-0.080, 0.036, 0.125], lambda p: True, PLAIN, (120, 28, 28), 6, 3)
    for z in (-0.07, 0.0, 0.07):                   # gold lines across the cover
        c.fill([-0.07, 0.036, z - 0.004], [0.07, 0.040, z + 0.004], lambda p: True, PLAIN, gold, 4, 4)
    c.fill([-0.04, 0.036, -0.03], [0.04, 0.041, 0.03], lambda p: True, PLAIN, gold, 4, 5)
    return c


def carrots():
    """Two carrots in the ground: their orange shoulders and a fan of feathery tops."""
    c = Cells(0.004)
    for k, (dx, dz, tilt) in enumerate(((-0.05, 0.0, 0.2), (0.06, 0.02, -0.25))):
        c.ball((dx, 0.012, dz), (0.034, 0.03, 0.034), PLAIN, (232, 122, 28), 10, 10 + k)
        for n in range(7):
            a = n * math.tau / 7 + k
            lean = 0.06 + 0.05 * (n % 3)
            top = (dx + math.cos(a) * lean + tilt * 0.1, 0.20 + 0.04 * (n % 2), dz + math.sin(a) * lean)
            c.limb((dx, 0.03, dz), top, 0.012, 0.007, PLAIN, (84 + 12 * (n % 3), 150, 62), 10, 20 + n)
            c.ball(top, (0.022, 0.016, 0.022), PLAIN, (96, 160, 70), 10, 30 + n)
    return c


def cabbage():
    """A round green cabbage in its outer leaves."""
    c = Cells(0.005)
    c.ball((0.0, 0.11, 0.0), (0.12, 0.11, 0.12), PLAIN, (150, 188, 104), 12, 1, bumps=0.06)
    c.ball((0.0, 0.13, 0.0), (0.09, 0.09, 0.09), PLAIN, (178, 208, 130), 10, 2)
    for n in range(7):
        a = n * math.tau / 7
        c.ball((math.cos(a) * 0.11, 0.045, math.sin(a) * 0.11), (0.09, 0.03, 0.08), PLAIN,
               (88, 138, 70), 12, 5 + n, bumps=0.1)
    return c


def herbs():
    """A small bushy herb with fine leaves and a few lilac flowers."""
    c = Cells(0.004)
    for n in range(11):
        a = n * 2.4
        r = 0.02 + 0.035 * (n % 4)
        top = (math.cos(a) * r, 0.14 + 0.05 * (n % 3), math.sin(a) * r)
        c.limb((0.0, 0.0, 0.0), top, 0.011, 0.008, PLAIN, (74, 128, 60), 10, 1 + n)
        c.ball(top, (0.032, 0.026, 0.032), PLAIN, (92 + 10 * (n % 3), 156, 74), 12, 20 + n)
    for n in range(4):
        a = n * 1.7 + 0.5
        c.ball((math.cos(a) * 0.05, 0.25, math.sin(a) * 0.05), (0.012, 0.012, 0.012), PLAIN,
               (176, 128, 210), 8, 40 + n)
    return c


def note():
    """The keeper's note: a sheet with lines of writing, held down by an ink pot."""
    c = Cells(0.008)
    paper, ink = (228, 214, 180), (66, 50, 40)

    def sheet(p):
        return abs(p[0]) <= 0.13 and abs(p[2]) <= 0.17

    c.fill([-0.13, 0.0, -0.17], [0.13, 0.008, 0.17], sheet, PLAIN, paper, 6, 8)
    for row in range(8):
        z = -0.12 + 0.032 * row
        end = 0.095 - 0.03 * ((row * 5) % 3 == 0) - 0.05 * (row == 7)
        c.fill([-0.1, 0.0, z], [end, 0.008, z + 0.008],
               lambda p: math.sin(p[0] * 210 + row) > -0.75, PLAIN, ink, 5, 9)
    c.fill([0.08, 0.0, -0.2], [0.17, 0.07, -0.11],
           lambda p: math.hypot(p[0] - 0.125, p[2] + 0.155) <= 0.038, PLAIN, (38, 44, 60), 4, 10)
    return c


def cassette():
    """An old portable cassette player, front towards +Z: speaker slats on the
    left, a cassette behind its window with two reels, knobs below, piano keys
    on top (the red one records) and a carrying handle."""
    c = Cells(0.005)
    shell, silver, dark = (66, 48, 36), (176, 170, 156), (34, 31, 28)
    cream, red, glass = (210, 200, 172), (176, 44, 32), (40, 46, 52)

    def box(lo, hi, rgb, seed, jitter=5):
        c.fill(lo, hi, lambda p: all(lo[a] <= p[a] <= hi[a] for a in range(3)),
               PLAIN, rgb, jitter, seed)

    def disc(x, y, r, z0, z1, rgb, seed):
        c.fill([x - r, y - r, z0], [x + r, y + r, z1],
               lambda p: math.hypot(p[0] - x, p[1] - y) <= r and z0 <= p[2] <= z1,
               PLAIN, rgb, 4, seed)

    def body(p):  # rounded long edges
        dx, dy = max(0.0, abs(p[0]) - 0.11), max(0.0, abs(p[1] - 0.07) - 0.06)
        return math.hypot(dx, dy) <= 0.012 and abs(p[2]) <= 0.035

    c.fill([-0.125, 0.0, -0.035], [0.125, 0.145, 0.035], body, PLAIN, shell, 7, 20)
    box((-0.112, 0.012, 0.035), (0.112, 0.128, 0.040), silver, 21)       # face
    for row in range(10):                                                # slats
        y = 0.024 + 0.01 * row
        box((-0.102, y, 0.040), (-0.022, y + 0.005, 0.045), dark, 22, 3)
    box((-0.004, 0.052, 0.040), (0.104, 0.118, 0.045), glass, 23, 3)     # window
    box((0.004, 0.058, 0.045), (0.096, 0.074, 0.050), (204, 146, 70), 24)  # label
    for x in (0.026, 0.074):                                             # reels
        disc(x, 0.093, 0.016, 0.045, 0.050, cream, 25)
        disc(x, 0.093, 0.006, 0.050, 0.055, dark, 26)
    for x in (0.022, 0.078):                                             # knobs
        disc(x, 0.031, 0.011, 0.040, 0.052, dark, 27)
        disc(x, 0.036, 0.003, 0.052, 0.057, silver, 28)
    disc(0.050, 0.031, 0.004, 0.040, 0.047, red, 29)                     # lamp
    for k in range(5):                                                   # keys
        x = -0.004 + 0.022 * k
        box((x, 0.145, -0.004), (x + 0.017, 0.157, 0.030),
            red if k == 0 else cream, 30 + k)
    for x in (-0.108, 0.100):                                            # handle
        box((x, 0.140, -0.028), (x + 0.008, 0.182, -0.016), dark, 36, 3)
    box((-0.108, 0.176, -0.028), (0.108, 0.188, -0.016), dark, 37, 3)
    return c


def lantern(lit=True, post=True):
    """An iron lantern on a short post: open sides, so the candle's flame shows.
    Without the post it sits straight on its foot (for the top of a pole)."""
    c = Cells(0.004)
    iron, edge, brass = (44, 40, 36), (70, 62, 52), (132, 100, 52)
    wax = (222, 204, 168)

    def disc(r, y0, y1, rgb, seed):
        c.fill([-r, y0, -r], [r, y1, r], lambda p: math.hypot(p[0], p[2]) <= r, PLAIN, rgb, 5, seed)

    def square(half, y0, y1, rgb, seed, hollow=0.0):
        c.fill([-half, y0, -half], [half, y1, half],
               lambda p: max(abs(p[0]), abs(p[2])) >= hollow, PLAIN, rgb, 5, seed)

    disc(0.030, 0.000, 0.012, iron, 11)                    # foot
    disc(0.014, 0.012, 0.024, edge, 12)
    disc(0.008, 0.024, 0.160, iron, 13)                    # post
    disc(0.014, 0.086, 0.096, brass, 14)                   # collar
    disc(0.016, 0.160, 0.172, edge, 15)
    square(0.046, 0.172, 0.184, iron, 16)                  # floor of the lantern
    for sx in (-1, 1):
        for sz in (-1, 1):                                 # corner bars
            c.fill([sx * 0.040 - 0.005, 0.184, sz * 0.040 - 0.005],
                   [sx * 0.040 + 0.005, 0.276, sz * 0.040 + 0.005], lambda p: True,
                   PLAIN, iron, 5, 17)
    square(0.046, 0.226, 0.232, edge, 18, hollow=0.041)    # middle rail
    square(0.048, 0.272, 0.284, iron, 19, hollow=0.034)    # eaves
    for i in range(10):                                    # pitched cap
        half = 0.056 - 0.0048 * i
        square(half, 0.284 + 0.004 * i, 0.288 + 0.004 * i, iron if i % 3 else edge, 20 + i,
               hollow=max(0.0, half - 0.012))
    disc(0.012, 0.320, 0.332, brass, 31)                   # finial and ring
    c.fill([-0.016, 0.330, -0.003], [0.016, 0.362, 0.003],
           lambda p: 0.009 <= math.hypot(p[0], p[1] - 0.346) <= 0.016, PLAIN, brass, 5, 32)
    disc(0.013, 0.184, 0.216, wax, 33)                     # candle
    disc(0.017, 0.184, 0.190, wax, 34)
    c.fill([-0.002, 0.216, -0.002], [0.002, 0.224, 0.002], lambda p: True, PLAIN, (30, 24, 20), 3, 35)
    if lit:
        def flame(p, scale):
            u = (p[1] - 0.220) / (0.040 * scale)
            if not 0.0 <= u <= 1.0:
                return False
            r = 0.0125 * scale * math.sin(math.pi * min(u * 0.72 + 0.14, 1.0)) * (1.0 - 0.55 * u)
            return math.hypot(p[0], p[2]) <= r
        c.fill([-0.016, 0.220, -0.016], [0.016, 0.262, 0.016], lambda p: flame(p, 1.0),
               GLOW, (255, 164, 52), 10, 36)
    if not post:    # cut the post out and let the lantern down onto the foot
        low, high = round(0.024 / c.voxel), round(0.172 / c.voxel)
        c.cells = {(i, j if j < low else j - (high - low), k): v
                   for (i, j, k), v in c.cells.items() if j < low or j >= high}
    return c


def wall_lantern(lit=True):
    """The lantern on a wall bracket: plate and brace at +Z (against the wall),
    the lamp hanging from the arm towards -Z."""
    c = Cells(0.004)
    iron, edge, brass = (44, 40, 36), (70, 62, 52), (132, 100, 52)
    wax = (222, 204, 168)

    def box(lo, hi, rgb, seed, mat=PLAIN, inside=lambda p: True):
        c.fill(lo, hi, inside, mat, rgb, 5, seed)

    def square(half, y0, y1, rgb, seed, hollow=0.0):
        box([-half, y0, -half], [half, y1, half], rgb, seed,
            inside=lambda p: max(abs(p[0]), abs(p[2])) >= hollow)

    box([-0.028, 0.020, 0.092], [0.028, 0.172, 0.100], iron, 41)       # wall plate
    for y in (0.034, 0.158):                                           # its bolts
        box([-0.008, y - 0.008, 0.086], [0.008, y + 0.008, 0.092], brass, 42)
    box([-0.006, 0.150, -0.006], [0.006, 0.162, 0.092], iron, 43)      # arm
    for i in range(24):                                                # brace
        t = i / 23.0
        y, z = 0.070 + 0.078 * t, 0.092 - 0.062 * t
        box([-0.004, y, z - 0.005], [0.004, y + 0.008, z + 0.005], edge, 44)
    box([-0.004, 0.132, -0.004], [0.004, 0.150, 0.004], brass, 45)     # hanger
    for i in range(10):                                                # pitched cap
        half = 0.052 - 0.0044 * i
        square(half, 0.098 + 0.004 * i, 0.102 + 0.004 * i, iron if i % 3 else edge, 46 + i,
               hollow=max(0.0, half - 0.012))
    square(0.046, 0.090, 0.098, iron, 57, hollow=0.032)                # eaves
    for sx in (-1, 1):
        for sz in (-1, 1):                                             # corner bars
            box([sx * 0.036 - 0.004, 0.026, sz * 0.036 - 0.004],
                [sx * 0.036 + 0.004, 0.092, sz * 0.036 + 0.004], iron, 58)
    square(0.042, 0.016, 0.028, iron, 59)                              # floor
    square(0.012, 0.004, 0.016, brass, 60)                             # drop
    box([-0.011, 0.028, -0.011], [0.011, 0.052, 0.011], wax, 61,
        inside=lambda p: math.hypot(p[0], p[2]) <= 0.011)
    box([-0.002, 0.052, -0.002], [0.002, 0.058, 0.002], (30, 24, 20), 62)
    if lit:
        def flame(p):
            u = (p[1] - 0.055) / 0.034
            if not 0.0 <= u <= 1.0:
                return False
            r = 0.012 * math.sin(math.pi * min(u * 0.72 + 0.14, 1.0)) * (1.0 - 0.55 * u)
            return math.hypot(p[0], p[2]) <= r
        c.fill([-0.016, 0.055, -0.016], [0.016, 0.09, 0.016], flame, GLOW, (255, 164, 52), 10, 63)
    return c


# ---------------------------------------------------------------- animals --
def mirrored(fn):
    """Call fn once for each side of the body (x = -1, +1)."""
    for side in (-1.0, 1.0):
        fn(side)


def gull():
    """A herring gull, wings spread, flying towards +Z."""
    c = Cells(0.02)
    white, grey, dark = (242, 242, 236), (150, 158, 170), (34, 32, 34)
    c.ball((0.0, 0.14, 0.0), (0.10, 0.095, 0.27), PLAIN, white, 5, 1)
    c.ball((0.0, 0.21, 0.27), (0.075, 0.07, 0.085), PLAIN, white, 4, 2)
    c.limb((0.0, 0.20, 0.33), (0.0, 0.185, 0.46), 0.028, 0.014, PLAIN, (232, 176, 40), 4, 3)
    mirrored(lambda s: c.ball((s * 0.062, 0.23, 0.30), (0.018, 0.018, 0.018), PLAIN, dark, 0, 4))
    # fanned tail
    c.fill([-0.14, 0.12, -0.44], [0.14, 0.16, -0.22],
           lambda p: abs(p[0]) <= 0.04 + (-0.22 - p[2]) * 0.42, PLAIN, white, 5, 5)

    def wing(p):
        span = abs(p[0])
        if not 0.07 <= span <= 0.74:
            return False
        t = (span - 0.07) / 0.67
        lead = 0.12 - 0.16 * t * t          # swept back towards the tip
        trail = -0.13 + 0.06 * t
        lift = 0.15 + 0.07 * math.sin(min(t * 1.6, 1.0) * math.pi * 0.5) - 0.05 * t * t
        return trail <= p[2] <= lead and abs(p[1] - lift) <= 0.021

    box = ([-0.76, 0.08, -0.16], [0.76, 0.28, 0.14])
    c.fill(*box, lambda p: wing(p) and abs(p[0]) < 0.60 and p[2] > -0.085, PLAIN, grey, 6, 6)
    c.fill(*box, lambda p: wing(p) and abs(p[0]) < 0.60 and p[2] <= -0.085, PLAIN, white, 5, 7)
    c.fill(*box, lambda p: wing(p) and abs(p[0]) >= 0.60, PLAIN, dark, 5, 8)
    return c


def sheep(seed):
    c = Cells(0.015)
    wool = [(234, 228, 212), (222, 214, 196), (240, 236, 226)][seed % 3]
    face = [(66, 54, 46), (52, 44, 40), (92, 74, 60)][seed % 3]
    c.ball((0.0, 0.55, -0.02), (0.235, 0.23, 0.38), FLEECE, wool, 8, seed, bumps=0.22)
    c.limb((0.0, 0.62, 0.24), (0.0, 0.76, 0.43), 0.13, 0.085, FLEECE, wool, 8, seed + 1)
    c.ball((0.0, 0.79, 0.52), (0.09, 0.10, 0.145), SKIN, face, 5, seed + 2)
    c.ball((0.0, 0.87, 0.47), (0.085, 0.055, 0.075), FLEECE, wool, 8, seed + 3, bumps=0.2)
    mirrored(lambda s: c.limb((s * 0.07, 0.83, 0.47), (s * 0.19, 0.80, 0.45), 0.032, 0.018,
                              SKIN, face, 4, seed + 4))
    mirrored(lambda s: c.ball((s * 0.082, 0.815, 0.575), (0.018, 0.018, 0.018), PLAIN,
                              (12, 10, 10), 0, seed + 5))
    for z in (-0.23, 0.22):
        mirrored(lambda s: c.limb((s * 0.12, 0.42, z), (s * 0.125, 0.02, z), 0.055, 0.042,
                                  SKIN, face, 5, seed + 6))
        mirrored(lambda s: c.ball((s * 0.125, 0.025, z + 0.012), (0.05, 0.03, 0.058), PLAIN,
                                  (30, 26, 24), 3, seed + 7))
    c.ball((0.0, 0.58, -0.42), (0.07, 0.085, 0.07), FLEECE, wool, 8, seed + 8)
    return c


def goat(seed):
    c = Cells(0.015)
    coat = [(172, 128, 86), (206, 196, 178)][seed % 2]
    patch = [(236, 228, 212), (96, 74, 56)][seed % 2]
    coat_mat, patch_mat = [(TAN, CREAM), (CREAM, BROWN)][seed % 2]
    dark, horn = (58, 46, 36), (112, 100, 84)
    c.ball((0.0, 0.57, -0.02), (0.165, 0.175, 0.35), coat_mat, coat, 10, seed)
    c.ball((0.05 if seed % 2 else -0.05, 0.62, -0.12), (0.15, 0.13, 0.17), patch_mat, patch, 8, seed + 1)
    c.limb((0.0, 0.62, 0.24), (0.0, 0.88, 0.40), 0.095, 0.058, coat_mat, coat, 8, seed + 2)
    c.ball((0.0, 0.91, 0.47), (0.068, 0.072, 0.115), coat_mat, coat, 8, seed + 3)
    c.ball((0.0, 0.88, 0.57), (0.045, 0.042, 0.055), patch_mat, patch, 5, seed + 4)
    c.limb((0.0, 0.85, 0.52), (0.0, 0.76, 0.50), 0.026, 0.008, patch_mat, patch, 5, seed + 5)
    mirrored(lambda s: c.limb((s * 0.045, 0.97, 0.46), (s * 0.095, 1.09, 0.36), 0.026, 0.014,
                              PLAIN, horn, 6, seed + 6))
    mirrored(lambda s: c.limb((s * 0.095, 1.09, 0.36), (s * 0.115, 1.08, 0.27), 0.015, 0.008,
                              PLAIN, horn, 6, seed + 7))
    mirrored(lambda s: c.limb((s * 0.06, 0.93, 0.43), (s * 0.17, 0.90, 0.40), 0.026, 0.012,
                              BROWN, dark, 4, seed + 8))
    mirrored(lambda s: c.ball((s * 0.062, 0.935, 0.515), (0.015, 0.015, 0.015), PLAIN,
                              (14, 12, 10), 0, seed + 9))
    for z in (-0.24, 0.20):
        mirrored(lambda s: c.limb((s * 0.095, 0.46, z), (s * 0.10, 0.02, z), 0.045, 0.028,
                                  coat_mat, coat, 7, seed + 10))
        mirrored(lambda s: c.ball((s * 0.10, 0.025, z + 0.008), (0.036, 0.028, 0.044), PLAIN,
                                  dark, 3, seed + 11))
    c.limb((0.0, 0.66, -0.35), (0.0, 0.78, -0.42), 0.04, 0.012, coat_mat, coat, 6, seed + 12)
    return c


def crab(seed):
    """A shore crab facing +X, so that walking towards +Z it goes sideways."""
    c = Cells(0.012)
    shell = [(196, 76, 42), (170, 92, 38), (208, 100, 52)][seed % 3]
    under, dark = (224, 168, 120), (18, 14, 12)
    c.ball((0.0, 0.135, 0.0), (0.13, 0.065, 0.19), PLAIN, shell, 14, seed)
    c.ball((0.01, 0.10, 0.0), (0.10, 0.04, 0.15), PLAIN, under, 8, seed + 1)
    for x in (-0.085, -0.01, 0.065):
        mirrored(lambda s: c.limb((x, 0.12, s * 0.15), (x * 1.5, 0.16, s * 0.28), 0.024, 0.018,
                                  PLAIN, shell, 10, seed + 2))
        mirrored(lambda s: c.limb((x * 1.5, 0.16, s * 0.28), (x * 1.9, 0.012, s * 0.34), 0.019, 0.012,
                                  PLAIN, shell, 10, seed + 3))
    mirrored(lambda s: c.limb((0.08, 0.12, s * 0.13), (0.20, 0.12, s * 0.17), 0.028, 0.026,
                              PLAIN, shell, 10, seed + 4))
    mirrored(lambda s: c.ball((0.235, 0.125, s * 0.155), (0.062, 0.042, 0.048), PLAIN, shell, 12, seed + 5))
    mirrored(lambda s: c.limb((0.10, 0.17, s * 0.05), (0.125, 0.235, s * 0.058), 0.013, 0.011,
                              PLAIN, under, 4, seed + 6))
    mirrored(lambda s: c.ball((0.127, 0.248, s * 0.059), (0.022, 0.022, 0.022), PLAIN, dark, 0, seed + 7))
    return c


# One file per animal in the world: layers are told apart by their file.
GULLS = ["isle_gull_%d" % i for i in range(1, 6)]
SHEEP = ["isle_sheep_%d" % i for i in range(1, 4)]
GOATS = ["isle_goat_%d" % i for i in range(1, 3)]
CRABS = ["isle_crab_%d" % i for i in range(1, 4)]

OBJECTS = {
    "isle_windmill_rotor": lambda: rotor(False),
    "isle_windmill_rotor_broken": lambda: rotor(True),
    "isle_cog": cog,
    "isle_note": note,
    "isle_pickaxe": pickaxe,
    "isle_bottle": bottle,
    "isle_coconuts": coconuts,
    "isle_rope": rope,
    "isle_axe": axe,
    "isle_chopblock": chopblock,
    "isle_corn": corn,
    "isle_recipebook": recipebook,
    "isle_carrots": carrots,
    "isle_cabbage": cabbage,
    "isle_herbs": herbs,
    "isle_hold_spade": hold_spade,
    "isle_hold_pick": hold_pick,
    "isle_hold_axe": hold_axe,
    "isle_hold_torch": hold_torch,
    "isle_cassette": cassette,
    "isle_lamp": lambda: lantern(True),
    "isle_lamp_off": lambda: lantern(False),
    "isle_lamp_jetty": lambda: lantern(True, post=False),
    "isle_lamp_jetty_off": lambda: lantern(False, post=False),
    "isle_lamp_barn": lambda: wall_lantern(True),
    "isle_lamp_barn_off": lambda: wall_lantern(False),
    **{name: gull for name in GULLS},
    **{name: (lambda i=i: sheep(i)) for i, name in enumerate(SHEEP)},
    **{name: (lambda i=i: goat(i)) for i, name in enumerate(GOATS)},
    **{name: (lambda i=i: crab(i)) for i, name in enumerate(CRABS)},
}

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("names", nargs="*", help="objects to write (default: all)")
    args = ap.parse_args()
    for name in args.names or OBJECTS:
        OBJECTS[name]().write(name)
