#!/usr/bin/env python3
"""Smooth and detail the inside of LighthouseIsle's barn.

Runs after isle_buildings.py:

    python3 tools/isle_barn_detail.py [--scenery DIR]

The barn is an imported mesh shell: two ragged layers with gaps between them.
This makes the walls solid and flat, gives the hall one even vaulted ceiling,
closes the holes in the floor, and adds a timber frame (posts, arched ribs,
wall plates, ridge beam), a door frame and furnishings. Doorways, windows, the
stair, the partition, the upper house, lamps and quest items stay as they are.
A barn that already has the frame is left alone.
"""
import argparse
import collections
import math
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from isle_buildings import (BEAM, BOARDS, CLOTH, FLOOR, STONE, THATCH,  # noqa: E402
                            TRIM, ROOT, dress, frame_of, read_layer,
                            to_cells, world, write_layer)

# the hall in the barn's own axes (u east, v north), metres
WALL_IN_U, WALL_OUT_U = 2.9, 3.2        # side walls: inner and outer face
WALL_IN_S, WALL_OUT_S = 3.35, 3.65      # south wall (negative v) and north wall
WALL_TOP = 2.5                          # above the floor: the roof starts here
STAIR = (0.6, 2.1, -2.7, 1.4)           # u0, u1, v0, v1 kept untouched
RIBS = (0.95, 2.15)                     # v of the arched ribs in the open hall
KEEP_CLEAR = ((-6.8, 2.5, -3.2),)       # quest items (game.json "items")
LAMP_BOXES = (((-6.0, 3.2, -5.0), (-5.8, 3.4, -4.8)),)   # game.json "regions"
STRUCTURE = {STONE, THATCH, BOARDS, BEAM, TRIM}


def in_stair(u, v):
    return STAIR[0] <= u <= STAIR[1] and STAIR[2] <= v <= STAIR[3]


class Barn:
    def __init__(self, cells, other):
        self.cells = cells
        self.other = other                    # the furnishing layer: never overlap
        self.floor = world(min(k[1] for k in cells))
        self.f = frame_of(cells, self.floor)
        self.columns = collections.defaultdict(list)   # (x, z) -> (u, v)
        xs, zs = [k[0] for k in cells], [k[2] for k in cells]
        for x in range(min(xs), max(xs) + 1):
            for z in range(min(zs), max(zs) + 1):
                self.columns[(x, z)] = self.f.local(world(x), world(z))
        self.y0 = min(k[1] for k in cells)
        self.added = self.removed = 0

    def y(self, j):
        return world(j) - self.floor

    def j(self, height):
        return self.y0 + int(round(height / 0.1))

    def protected(self, k):
        p = [world(i) for i in k]
        if any(math.dist(p, c) < 0.45 for c in KEEP_CLEAR):
            return True
        return any(all(lo[a] - 0.15 <= p[a] <= hi[a] + 0.15 for a in range(3))
                   for lo, hi in LAMP_BOXES)

    def put(self, k, mat, replace=False):
        if self.protected(k) or k in self.other:
            return
        if k in self.cells and not replace:
            return
        if k not in self.cells:
            self.added += 1
        c = [mat, k[0], k[1], k[2], 60, 200, 0]    # position seeds the jitter
        dress(c, mat)
        self.cells[k] = c

    def take(self, k):
        if k in self.cells and not self.protected(k) and self.cells[k][0] in STRUCTURE:
            del self.cells[k]
            self.removed += 1

    # ---- walls ------------------------------------------------------------
    def walls(self):
        """The side and north walls as one solid slab between their faces each;
        doors and windows are the gaps that survive a closing of the wall's own
        picture. The south wall stays as it is: the way to the stair runs so
        close along it that a thicker wall stops the player."""
        sides = (("w", lambda u, v: (-u, v), WALL_IN_U, WALL_OUT_U),
                 ("e", lambda u, v: (u, v), WALL_IN_U, WALL_OUT_U),
                 ("n", lambda u, v: (v, u), WALL_IN_S, WALL_OUT_S))
        for name, axes, inner, outer in sides:
            half = (WALL_OUT_S if name in "we" else WALL_OUT_U) + 0.05
            band = collections.defaultdict(list)   # (along, j) -> [(depth, column)]
            for (x, z), (u, v) in self.columns.items():
                depth, along = axes(u, v)
                if not (inner - 0.3 <= depth <= outer + 0.05) or abs(along) > half:
                    continue
                for j in range(self.j(0.3), self.j(WALL_TOP) + 1):
                    band[(int(math.floor(along * 10)), j)].append((depth, (x, z)))
            filled = {key for key, items in band.items()
                      if any((c[0], key[1], c[1]) in self.cells
                             for d, c in items if d >= inner - 0.05)}
            for _ in range(2):                       # close pinholes and notches
                grow = {key for key in band if key not in filled and
                        sum((key[0] + a, key[1] + b) in filled
                            for a in (-1, 0, 1) for b in (-1, 0, 1)) >= 5}
                filled |= grow
            for key, items in band.items():
                along, j = key
                for depth, (x, z) in items:
                    k = (x, j, z)
                    if depth >= inner and key in filled:
                        if self.y(j) <= 0.55:
                            mat = STONE
                        else:
                            mat = BOARDS
                        old = self.cells.get(k)
                        if old is None or (depth < inner + 0.12 and
                                           old[0] in (BEAM, THATCH)):
                            self.put(k, mat, replace=True)
                    elif depth < inner - 0.02 and self.y(j) > 0.6:
                        u, v = self.columns[(x, z)]
                        old = self.cells.get(k)
                        # ragged bits standing proud of the inner face
                        if (old and old[0] in (BOARDS, BEAM, THATCH) and
                                not in_stair(u, v) and not -2.85 <= v <= -2.45 and
                                self._stub(k, axes, inner)):
                            self.take(k)

    def _stub(self, k, axes, inner):
        """True when nothing carries on from this cell further into the hall."""
        depth = axes(*self.columns[(k[0], k[2])])[0]
        for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            c = (k[0] + dx, k[2] + dz)
            if c in self.columns and (c[0], k[1], c[1]) in self.cells:
                if axes(*self.columns[c])[0] < depth - 0.05:
                    return False
        return True

    # ---- the vault --------------------------------------------------------
    def profile(self):
        """Height of the ceiling above the floor, by distance from the middle."""
        found = collections.defaultdict(list)
        for (x, z), (u, v) in self.columns.items():
            if not (0.5 <= v <= 3.1) or abs(u) > WALL_IN_U or in_stair(u, v):
                continue
            for j in range(self.j(2.4), self.j(5.0)):
                if (x, j, z) in self.cells:
                    found[int(abs(u) * 5)].append(self.y(j))
                    break
        bins = {b: sorted(h)[len(h) // 2] for b, h in found.items()}
        raw = [bins.get(b, bins[min(bins, key=lambda o: abs(o - b))])
               for b in range(int(WALL_IN_U * 5) + 1)]
        # even it out, and never let it rise towards the walls
        smooth = [sum(raw[max(0, i - 2):i + 3]) / len(raw[max(0, i - 2):i + 3])
                  for i in range(len(raw))]
        for i in range(1, len(smooth)):
            smooth[i] = min(smooth[i], smooth[i - 1])

        def at(u):
            p = min(abs(u) * 5 - 0.5, len(smooth) - 1.001)
            i = max(0, int(p))
            t = min(1.0, max(0.0, p - i))
            return smooth[i] * (1 - t) + smooth[i + 1] * t
        return at

    def vault(self, ceiling):
        for (x, z), (u, v) in self.columns.items():
            if abs(u) > WALL_IN_U or not (-2.45 <= v <= WALL_IN_S) or in_stair(u, v):
                continue
            h = ceiling(u)
            low, high = self.j(h), self.j(h + 0.45)
            roof = [j for j in range(self.j(h - 0.35), high + 1)
                    if (x, j, z) in self.cells]
            if not roof:
                continue                      # an opening: leave it open
            # a wall or post reaching up from below is not ragged ceiling
            standing = (x, self.j(h - 0.55), z) in self.cells and \
                (x, self.j(h - 0.45), z) in self.cells
            # towards the walls the old surfaces close the corner to the wall
            # top: nothing is taken there, or a slit opens
            if not standing and abs(u) <= WALL_IN_U - 0.35:
                for j in roof:
                    if j < low:
                        self.take((x, j, z))
            for j in range(low, max(low + 2, max(roof)) + 1):
                self.put((x, j, z), BOARDS)

    def floor_holes(self):
        for level in (0.0, 0.1, 0.2):
            j = self.j(level)
            holes = []
            for (x, z), (u, v) in self.columns.items():
                if abs(u) > WALL_IN_U or abs(v) > WALL_IN_S:
                    continue
                k = (x, j, z)
                if k in self.cells or k in self.other:
                    continue
                around = sum((x + a, j, z + b) in self.cells or
                             (x + a, j, z + b) in self.other
                             for a, b in ((1, 0), (-1, 0), (0, 1), (0, -1)))
                if around >= 3:
                    holes.append(k)
            for k in holes:
                self.put(k, FLOOR)

    # ---- building with boxes in the barn's axes ---------------------------
    def box(self, u0, u1, y0, y1, v0, v1, mat, replace=False, where=None):
        for (x, z), (u, v) in self.columns.items():
            if u0 <= u <= u1 and v0 <= v <= v1:
                for j in range(self.j(y0), self.j(y1) + 1):
                    if where is None or where(u, self.y(j), v):
                        self.put((x, j, z), mat, replace)

    def frame(self, ceiling):
        beam = 0.3                  # three voxels: two-wide beams show a slit
        for side in (-1, 1):
            lo, hi = sorted((side * (WALL_IN_U - beam), side * (WALL_IN_U + 0.02)))
            for v in RIBS + (3.2,):
                if side > 0 and in_stair(1.9, v):
                    continue
                self.box(lo, hi, 0.2, ceiling(lo if side > 0 else hi), v - 0.15,
                         v + 0.15, BEAM, replace=True)
                self.box(lo - 0.05, hi + 0.05, 0.2, 0.45, v - 0.2, v + 0.2, STONE)
            # wall plate along the top of the wall
            self.box(lo, hi, 2.3, 2.45, 0.35 if side < 0 else 1.45, WALL_IN_S, BEAM,
                     replace=True)
        for v in RIBS:
            for (x, z), (u, w) in self.columns.items():
                if abs(w - v) > 0.15 or abs(u) > WALL_IN_U - 0.05 or in_stair(u, w):
                    continue
                h = ceiling(u)
                for j in range(self.j(h - 0.2), self.j(h) + 1):
                    self.put((x, j, z), BEAM, replace=True)
        apex = ceiling(0.0)
        self.box(-0.1, 0.1, apex - 0.3, apex - 0.12, 0.35, WALL_IN_S, BEAM)
        for v in RIBS:                         # a short king post under the apex
            self.box(-0.1, 0.1, apex - 0.75, apex - 0.2, v - 0.1, v + 0.1, BEAM)
            self.box(-1.1, 1.1, apex - 0.9, apex - 0.74, v - 0.1, v + 0.1, BEAM)

    def doors(self):
        """Squared timber jambs and a lintel around the north doorway. The
        south one gets none: the way to the stair passes right beside it."""
        for sign in (1,):
            probe = [u for (x, z), (u, v) in self.columns.items()
                     if WALL_IN_S <= sign * v <= WALL_OUT_S and abs(u) < 1.6 and
                     (x, self.j(1.2), z) not in self.cells]
            if len(probe) < 20:
                continue
            left, right = min(probe), max(probe)
            v0, v1 = sorted((sign * (WALL_IN_S - 0.1), sign * (WALL_OUT_S + 0.1)))
            for a, b in ((left - 0.32, left - 0.02), (right + 0.02, right + 0.32)):
                self.box(a, b, 0.2, 2.35, v0, v1, BEAM, replace=True)
            self.box(left - 0.42, right + 0.42, 2.36, 2.65, v0, v1, BEAM, replace=True)

    # ---- furnishings ------------------------------------------------------
    def rounded(self, u, v, base, height, radius, mat, band=None, bulge=0.0):
        """A barrel or sack standing at (u, v)."""
        def inside(a, y, b):
            t = (y - base) / height
            r = radius + bulge * math.sin(math.pi * min(1.0, max(0.0, t)))
            return math.hypot(a - u, b - v) <= r
        reach = radius + abs(bulge) + 0.05
        self.box(u - reach, u + reach, base, base + height, v - reach, v + reach,
                 mat, where=inside)
        if band:
            for t in (0.2, 0.8):
                y = base + t * height
                self.box(u - reach, u + reach, y, y + 0.01, v - reach, v + reach,
                         band, replace=True, where=inside)

    def furnish(self):
        g = 0.3                                       # on top of the floor boards
        # hay bales stacked against the west wall, strapped
        for u0, y0, v0 in ((-2.88, g, 0.45), (-2.88, g, 1.35), (-2.05, g, 0.6),
                           (-2.85, g + 0.5, 0.85)):
            self.box(u0, u0 + 0.75, y0, y0 + 0.45, v0, v0 + 0.75, THATCH, replace=True)
            for s in (0.15, 0.55):
                self.box(u0, u0 + 0.75, y0, y0 + 0.45, v0 + s, v0 + s + 0.08, TRIM,
                         replace=True,
                         where=lambda a, h, b, y0=y0: h > y0 + 0.38)
        # barrels beside the north door
        for u, v in ((1.45, 2.95), (1.5, 2.35)):
            self.rounded(u, v, g, 0.8, 0.24, BOARDS, band=BEAM, bulge=0.06)
        # sacks in the north-west corner
        for u, v, r in ((-1.75, 3.0, 0.26), (-2.15, 3.05, 0.22), (-1.45, 3.1, 0.18)):
            self.rounded(u, v, g, 0.5, r * 0.7, TRIM, bulge=r * 0.45)
            self.rounded(u, v, g + 0.5, 0.1, 0.07, CLOTH)
        # tool wall on the partition: a board, a bench and tools one voxel thick
        face = 0.34
        self.box(-2.55, -1.0, 0.95, 1.75, face, face + 0.08, BOARDS)
        self.box(-2.6, -0.95, g + 0.65, g + 0.74, face, face + 0.45, FLOOR)
        for u in (-2.5, -1.05):
            self.box(u - 0.05, u + 0.05, g, g + 0.64, face + 0.3, face + 0.4, BEAM)
        for u, y0, y1 in ((-2.3, 1.15, 1.65), (-1.9, 1.25, 1.65), (-1.5, 1.05, 1.65)):
            self.box(u, u + 0.06, y0, y1, face + 0.1, face + 0.16, BEAM)
            self.box(u - 0.14, u + 0.2, y0, y0 + 0.06, face + 0.1, face + 0.16, STONE)


def detail(cells, other):
    barn = Barn(cells, other)
    ceiling = barn.profile()
    barn.walls()
    barn.vault(ceiling)
    barn.floor_holes()
    barn.frame(ceiling)
    barn.doors()
    barn.furnish()
    return barn


def furnished(cells):
    """Whether the hay is stacked already: an empty barn has none indoors."""
    barn = Barn(cells, {})
    count = sum(1 for (x, z), (u, v) in barn.columns.items()
                if -2.8 <= u <= -2.2 and 0.55 <= v <= 1.1 and
                cells.get((x, barn.j(0.5), z), [0])[0] == THATCH)
    return count >= 10


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    args = ap.parse_args()
    scenery = os.path.abspath(args.scenery)

    def load(name):
        return to_cells(read_layer(os.path.join(scenery, name + ".vxw")))

    cells, other = load("isle_barn"), load("isle_interiors")
    if furnished(cells):
        print("isle_barn: already detailed")
        return
    barn = detail(cells, other)
    print("barn: +%d voxels, -%d ragged voxels" % (barn.added, barn.removed))
    manifest = os.path.join(scenery, "world.json")
    with open(manifest, "rb") as fh:
        before = fh.read()
    write_layer(scenery, "isle_barn", cells)
    with open(manifest, "wb") as fh:      # the writer rewrites it; nothing changed
        fh.write(before)


if __name__ == "__main__":
    main()
