#!/usr/bin/env python3
"""Build LighthouseIsle's wind pump after its reference picture.

    VF_SCENERY=LighthouseIsle python3 tools/isle_nature.py --only isle_windmill
    python3 tools/isle_micro.py isle_windmill_rotor isle_windmill_rotor_broken
    python3 tools/isle_windpump.py [--scenery DIR]

The first lays the stone feet (world voxels), the second the wheel and its
broken twin, this one the timber tower and the rusty drive pipe to the
generator house (fine meshes) and puts all of them into world.json. The house
leaves the pipe to this tool (tools/isle_genhouse.py). Run with the game closed.

The reference's viewpoint, in the world:
--cam 17.585 2.33 -9.68 17.585 5.77 -1.95

Coordinates here: x and z in metres from the tower's axis (+x is on the left of
someone facing the wheel), h above the tower's base level.
"""
import argparse
import json
import math
import os
import random
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isle_genhouse as house  # noqa: E402  where the drive pipe ends
import isle_micro  # noqa: E402
import isle_nature as nature  # noqa: E402
from isle_barn import ground_heights  # noqa: E402
from isle_lighthouse import TONE, manifest, write_micro  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# textured materials the scenery already binds (world.json)
# (53 is a photo of grey-brown stonework: on a narrow beam it reads as
# weather-bleached wood)
WEATHERED, TIMBER, BARK, RUST, IRON, PLATE, REDRUST = 53, 38, 17, 27, 45, 25, 23
TONE.update({REDRUST: (134, 64, 42), WEATHERED: (112, 104, 92), TIMBER: (82, 60, 44), BARK: (96, 58, 30),
             RUST: (92, 66, 48), IRON: (40, 38, 36), PLATE: (110, 76, 48)})

AXIS_X, AXIS_Z = nature.windmill_axis()
BASE_Y = nature.WM_HUB_Y - nature.WM_HUB_UP
PLATFORM = nature.WM_PLATFORM
LEVELS = (1.35, 2.8, 4.2, PLATFORM)
CORNERS = ((-1, -1), (1, -1), (1, 1), (-1, 1))


def half(h):
    return nature.WM_BASE + (nature.WM_TOP - nature.WM_BASE) * h / PLATFORM


def world(p):
    return (AXIS_X + p[0], BASE_Y + p[1], AXIS_Z + p[2])


def hexa(points, mat, faces=None):
    """Eight points in tower coordinates, bit 0 = along, 1 = up, 2 = out."""
    return ([world(p) for p in points], mat, TONE[mat], faces)


def box(x0, x1, h0, h1, z0, z1, mat):
    return hexa([(x1 if n & 1 else x0, h1 if n & 2 else h0, z1 if n & 4 else z0)
                 for n in range(8)], mat)


def unit(v):
    n = math.sqrt(sum(c * c for c in v))
    return [c / n for c in v]


def across(d):
    """Two unit vectors square to the direction d."""
    up = (0.0, 1.0, 0.0) if abs(d[1]) < 0.9 else (1.0, 0.0, 0.0)
    s = unit((d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0]))
    t = (s[1] * d[2] - s[2] * d[1], s[2] * d[0] - s[0] * d[2], s[0] * d[1] - s[1] * d[0])
    return s, t


def beam(p, q, wide, deep, mat):
    """A squared timber from p to q."""
    d = unit([q[i] - p[i] for i in range(3)])
    s, t = across(d)
    return hexa([[(q if n & 1 else p)[i] + s[i] * (wide / 2 if n & 2 else -wide / 2)
                  + t[i] * (deep / 2 if n & 4 else -deep / 2) for i in range(3)]
                 for n in range(8)], mat)


def tube(p, q, radius, mat, sides=8):
    """A round bar from p to q: its mantle and its two ends."""
    d = unit([q[i] - p[i] for i in range(3)])
    s, t = across(d)
    out = []
    for k in range(sides):
        pts = []
        for n in range(8):
            a = (k + (n & 1)) * math.tau / sides
            r = radius if n & 4 else radius * 0.25
            end = q if n & 2 else p
            pts.append([end[i] + r * (math.cos(a) * s[i] + math.sin(a) * t[i]) for i in range(3)])
        out.append(hexa(pts, mat))
    return out


def lerp(a, b, t):
    return [a[i] + (b[i] - a[i]) * t for i in range(3)]


# ---------------------------------------------------------------- the tower --
def tower(ground, rng):
    s = []
    wood = lambda: WEATHERED if rng.random() < 0.45 else TIMBER

    def corner(c, h, out=0.0):
        w = half(h) + out
        return (c[0] * w, h, c[1] * w)

    # legs, in a length for each bay so that their weathering varies
    for c in CORNERS:
        x, z = c[0] * nature.WM_BASE, c[1] * nature.WM_BASE
        foot = ground(AXIS_X + x, AXIS_Z + z) + 0.34 - BASE_Y
        stops = [min(foot, 0.6)] + list(LEVELS)
        for h0, h1 in zip(stops, stops[1:]):
            s.append(beam(corner(c, h0), corner(c, h1 + 0.01), 0.175, 0.175, wood()))
        s.append(box(x - 0.09, x + 0.09, stops[0] - 0.02, stops[0] + 0.12, z - 0.12, z + 0.12, IRON))
        # a second, split plank nailed to the outer side of the leg
        s.append(beam(corner(c, 0.5, 0.07), corner(c, 2.9 + rng.uniform(-0.4, 0.5), 0.07),
                      0.06, 0.06, wood()))
    # beams round every level, their ends standing out, and crossed braces
    for number, h in enumerate(LEVELS):
        for n in range(4):
            a, b = CORNERS[n], CORNERS[(n + 1) % 4]
            pa, pb = corner(a, h, 0.07), corner(b, h, 0.07)
            thick = 0.18 if number < 3 else 0.13
            s.append(beam(lerp(pa, pb, -0.09), lerp(pa, pb, 1.09), thick, 0.1, wood()))
            for p in (pa, pb):                              # bolt heads
                q = lerp(p, (0.0, p[1], 0.0), -0.11)
                s.append(box(q[0] - 0.022, q[0] + 0.022, q[1] - 0.022, q[1] + 0.022,
                             q[2] - 0.022, q[2] + 0.022, IRON))
    for h0, h1 in zip(LEVELS, LEVELS[1:]):
        for n in range(4):
            a, b = CORNERS[n], CORNERS[(n + 1) % 4]
            s.append(beam(corner(a, h0 + 0.06, 0.045), corner(b, h1 - 0.06, 0.045), 0.1, 0.05, wood()))
            s.append(beam(corner(b, h0 + 0.06, -0.015), corner(a, h1 - 0.06, -0.015), 0.1, 0.05, wood()))
    # the pipe up the middle, with its couplings
    s += tube((0.0, 0.2, 0.0), (0.0, PLATFORM, 0.0), 0.13, REDRUST)
    for h in (0.55,) + LEVELS[:-1]:
        s += tube((0.0, h - 0.06, 0.0), (0.0, h + 0.06, 0.0), 0.17, RUST)
    s += tube((0.18, 0.2, 0.07), (0.1, PLATFORM, 0.04), 0.022, IRON, 4)      # the pump rod
    # the platform and its low rail
    for k in range(6):
        x = -0.36 + 0.12 * k
        s.append(box(x, x + 0.11, PLATFORM, PLATFORM + 0.06, -0.38, 0.38, wood()))
    for sx in (-0.35, 0.35):
        for z in (-0.37, 0.0, 0.37):
            s.append(beam((sx, PLATFORM, z), (sx, PLATFORM + 0.24, z), 0.025, 0.025, IRON))
        s.append(beam((sx, PLATFORM + 0.23, -0.38), (sx, PLATFORM + 0.23, 0.38), 0.022, 0.022, IRON))
    for z in (-0.37, 0.37):
        s.append(beam((-0.35, PLATFORM + 0.23, z), (0.35, PLATFORM + 0.23, z), 0.022, 0.022, IRON))
    # the head: a timber post, the iron gear case and the axle to the wheel
    hub = nature.WM_HUB_UP
    wheel_z = -nature.WM_HUB_FRONT * nature.VOXEL
    for x0, x1 in ((-0.28, -0.1), (-0.095, 0.095), (0.1, 0.28)):
        s.append(box(x0, x1, PLATFORM + 0.06, hub + 0.2 + rng.uniform(-0.02, 0.03), -0.17, 0.2,
                     wood()))
    for h in (PLATFORM + 0.18, hub + 0.05):
        s.append(box(-0.3, 0.3, h, h + 0.05, -0.19, 0.22, RUST))
    s.append(box(-0.15, 0.15, hub - 0.16, hub + 0.14, -0.32, -0.17, RUST))
    s += tube((0.0, hub, wheel_z + 0.1), (0.0, hub, -0.2), 0.055, IRON)
    for dx, dh in ((-0.3, -0.35), (0.3, -0.35)):                    # struts of the gear case
        s.append(beam((dx * 0.4, hub, -0.4), (dx, hub + dh, -0.15), 0.03, 0.03, IRON))
    return s


# ------------------------------------------------------------ the drive pipe --
def drive(rng):
    """The shaft in its pipe from the generator house to the tower."""
    s = []

    def local(p):
        return (p[0] - AXIS_X, p[1] - BASE_Y, p[2] - AXIS_Z)

    start = local(house.DRIVE[0])
    end = (-half(2.8) - 0.03, 2.8, -half(2.8) - 0.03)          # the tower's near leg
    s += tube(start, end, 0.14, REDRUST)
    length = math.dist(start, end)
    for at, long, radius, mat in ((0.03, 0.12, 0.23, RUST), (0.17, 0.5, 0.17, RUST),
                                  (0.72, 0.09, 0.19, PLATE), (1.55, 0.12, 0.185, RUST),
                                  (2.4, 0.3, 0.162, PLATE), (length - 0.2, 0.2, 0.19, RUST)):
        if at + long <= length + 0.01:
            s += tube(lerp(start, end, at / length), lerp(start, end, min(1.0, (at + long) / length)),
                      radius, mat)
    # the elbow under it by the house, with a nozzle hanging down
    knee = lerp(start, end, 0.28 / length)
    s += tube((knee[0], knee[1] - 0.05, knee[2]), (knee[0], knee[1] - 0.34, knee[2]), 0.15, RUST)
    s += tube((knee[0], knee[1] - 0.34, knee[2]), (knee[0], knee[1] - 0.42, knee[2]), 0.18, PLATE)
    s += tube((knee[0], knee[1] - 0.42, knee[2]), (knee[0], knee[1] - 0.66, knee[2]), 0.085, IRON)
    # the thin rod that runs above it
    lift = lambda p, h: (p[0], p[1] + h, p[2])
    s += tube(lift(start, 0.25), lift(end, 0.22), 0.018, IRON, 4)
    for t in (0.1, 0.5, 0.92):
        p = lerp(start, end, t)
        s.append(beam(lift(p, 0.08), lift(p, 0.26), 0.025, 0.025, IRON))
    return s


def place_wheel(scenery):
    """The manifest position of the wheel: its box centred on the axle."""
    size = isle_micro.rotor().size()
    hub = nature.windmill_hub()
    pos = [round(hub[a] - size[a] / 2, 3) for a in range(3)]
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    pattern = r'("name": "isle_windmill_rotor",\s*"pos": )\[[^\]]*\]'
    new, count = re.subn(pattern, lambda m: m.group(1) + json.dumps(pos), text)
    if count != 1:
        raise SystemExit("could not place the wheel in " + path)
    if new != text:
        with open(path + ".tmp", "w", encoding="utf-8") as fh:
            fh.write(new)
        os.replace(path + ".tmp", path)
    print("wheel at", pos)


def build(scenery):
    ground = ground_heights(scenery, AXIS_X - 1.5, AXIS_X + 1.5, AXIS_Z - 1.5, AXIS_Z + 1.5, 0.2)
    rng = random.Random(1931)
    return [write_micro(scenery, "isle_wm_tower", tower(ground, rng), 0.025),
            write_micro(scenery, "isle_wm_drive", drive(rng), 0.025)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    scenery = os.path.abspath(ap.parse_args().scenery)
    micro = build(scenery)
    place_wheel(scenery)
    manifest(scenery, micro)


if __name__ == "__main__":
    main()
