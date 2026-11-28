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
TAN, CREAM, BROWN, SKIN = 31, 32, 33, 34


class Cells:
    """A sparse object on its own lattice, in metres."""

    def __init__(self, voxel):
        self.voxel = voxel
        self.cells = {}

    def put(self, i, j, k, mat, rgb, jitter=6, seed=0):
        h = (i * 73856093 ^ j * 19349663 ^ k * 83492791 ^ seed * 2654435761) & 0xFFFF
        d = int((h / 65535.0 - 0.5) * 2 * jitter)
        self.cells[(i, j, k)] = (mat, tuple(max(0, min(255, c + d)) for c in rgb))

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
                f.write("%d %d %d %d %d %d %d\n"
                        % (i - lo[0], j - lo[1], k - lo[2], mat, *rgb))
            path = f.name
        env = dict(os.environ, VF_SCENERY="LighthouseIsle")
        p = subprocess.run([TOOL, "--cells", path, "--voxel", str(self.voxel), "--out", name],
                           capture_output=True, text=True, cwd=ROOT, env=env, check=False)
        os.unlink(path)
        if p.returncode:
            raise SystemExit(p.stdout + p.stderr)
        print("%-24s %6d cells  %.2f x %.2f x %.2f m" % (name, len(self.cells), *self.size()))


# --------------------------------------------------------------- windmill --
ROTOR_RADIUS = 1.7
ROTOR_BLADES = 10


def rotor(broken=False):
    """The wind wheel, in the X-Y plane about (0, 0). The broken one lacks four
    blades, has one snapped short and a gap in its rim; the blades reaching
    furthest are kept so both wheels share one placement."""
    c = Cells(0.03)
    step = math.tau / ROTOR_BLADES
    missing = {1, 4, 6, 9} if broken else set()
    snapped = {3} if broken else set()

    def blade_of(x, y):
        a = math.atan2(y, x)
        n = int(math.floor(a / step + 0.5))
        return n % ROTOR_BLADES, a - n * step

    def blade(p):
        r = math.hypot(p[0], p[1])
        if not (0.36 <= r <= ROTOR_RADIUS):
            return False
        n, off = blade_of(p[0], p[1])
        if n in missing or (n in snapped and r > 0.95):
            return False
        return abs(off) <= 0.19

    box = ([-ROTOR_RADIUS, -ROTOR_RADIUS, -0.03], [ROTOR_RADIUS, ROTOR_RADIUS, 0.03])
    c.fill(*box, lambda p: blade(p) and math.hypot(p[0], p[1]) < 1.45, PLAIN, (226, 220, 204), 8, 1)
    c.fill(*box, lambda p: blade(p) and math.hypot(p[0], p[1]) >= 1.45, PLAIN, (168, 58, 44), 8, 2)

    def spoke(p):
        r = math.hypot(p[0], p[1])
        n, off = blade_of(p[0], p[1])
        return 0.12 <= r < 0.4 and abs(off) * r <= 0.035

    c.fill([-0.4, -0.4, -0.03], [0.4, 0.4, 0.03], spoke, WOOD, (92, 66, 44), 8, 3)

    def rim(p):
        r = math.hypot(p[0], p[1])
        n, off = blade_of(p[0], p[1])
        gap = broken and (n == 4 or (n == 6 and off < 0.05))
        return 0.98 <= r <= 1.07 and not gap

    c.fill([-1.07, -1.07, 0.03], [1.07, 1.07, 0.09], rim, WOOD, (104, 76, 50), 8, 4)
    c.fill([-0.2, -0.2, -0.09], [0.2, 0.2, 0.09],
           lambda p: math.hypot(p[0], p[1]) <= 0.19, PLAIN, (66, 62, 60), 5, 5)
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
