#!/usr/bin/env python3
"""LighthouseIsle's fire pit (game.json "fire"): a ring of stones, scorched
ground, three logs, a spit on two forked posts, and a cone of kindling.

    python3 tools/isle_campfire.py

Writes scenery/LighthouseIsle/isle_campfire.vxw through `vf_mcp write_object`.
The kindling is authored as the fire's FLAMES (material 10, glowing); a new game
paints those cells to charred wood (material 17) and the game paints them back
to glowing while the fire burns (game.json region "campfire", the same way the
lamps are switched). Run with the built vf_mcp; the pit stands in the open meadow beside the gravel path,
at least 4 m from any trunk.
"""
import math
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isle_barn as barn  # noqa: E402  terrain heights
from isle_buildings import ROOT, index, write_layer  # noqa: E402

CENTRE = (-6.5, -16.0)              # where the pit is (m); also in game.json "fire"
STONE, WOOD, FLAME, CHAR = 35, 6, 10, 17
TONE = {STONE: (104, 96, 88), WOOD: (150, 98, 58), FLAME: (255, 120, 30), CHAR: (44, 34, 28)}


def put(cells, i, j, k, mat, rng, tone=None):
    r, g, b = tone or TONE[mat]
    d = rng.randint(-10, 10)
    cells[(i, j, k)] = [mat] + [max(0, min(255, c + d)) for c in (r, g, b)] + [0, 240, 0]


def main():
    scenery = os.path.join(ROOT, "scenery", "LighthouseIsle")
    cx, cz = CENTRE
    ground = barn.ground_heights(scenery, cx - 1.6, cx + 1.6, cz - 1.6, cz + 1.6, 0.25)
    rng = random.Random(11)
    cells = {}
    i0, k0 = index(cx), index(cz)
    base = index(ground(cx, cz))              # the first cell above the ground at the middle

    def floor_at(i, k):                      # the cell the ground ends in at (i, k)
        return index(ground((i - i0) * 0.1 + cx, (k - k0) * 0.1 + cz))

    # scorched earth inside the ring
    for di in range(-5, 6):
        for dk in range(-5, 6):
            if math.hypot(di, dk) <= 5.2:
                put(cells, i0 + di, floor_at(i0 + di, k0 + dk) - 1, k0 + dk, CHAR, rng)
    # the ring of stones: each a block two cells wide and two or three high
    n = 14
    for s in range(n):
        a = s * math.tau / n + rng.uniform(-0.08, 0.08)
        r = 6.2 + rng.uniform(-0.4, 0.4)
        ci, ck = i0 + int(round(r * math.cos(a))), k0 + int(round(r * math.sin(a)))
        floor = floor_at(ci, ck)
        for di in range(2):
            for dk in range(2):
                for dj in range(rng.choice((3, 3, 4))):
                    put(cells, ci + di, floor - 1 + dj, ck + dk, STONE, rng)
    # three logs lying like the spokes of a wheel, a hand's width thick
    for q in range(3):
        a = q * math.tau / 3 + 0.5
        for step in range(1, 8):
            pi = i0 + int(round(step * math.cos(a)))
            pk = k0 + int(round(step * math.sin(a)))
            for di in range(2):
                for dk in range(2):
                    put(cells, pi + di, base, pk + dk, WOOD, rng)
    # the spit: two forked posts and a bar across them
    for side in (-1, 1):
        pi = i0 + side * 8
        floor = floor_at(pi, k0)
        for dj in range(-1, 8):
            put(cells, pi, floor + dj, k0, WOOD, rng)
        for dk in (-1, 1):                    # the fork
            put(cells, pi, floor + 7, k0 + dk, WOOD, rng)
            put(cells, pi, floor + 8, k0 + dk, WOOD, rng)
    for pi in range(i0 - 8, i0 + 9):
        put(cells, pi, floor_at(i0 - 8, k0) + 7, k0, WOOD, rng)
    # the kindling cone = the flames: solid at the foot, a hollow shell above
    for h in range(0, 8):
        radius = 3.0 - 0.36 * h
        if radius < 0.4:
            put(cells, i0, base + 1 + h, k0, FLAME, rng)
            break
        for di in range(-4, 5):
            for dk in range(-4, 5):
                d = math.hypot(di, dk)
                if d <= radius and (h < 2 or d >= radius - 1.1) and rng.random() > 0.12:
                    put(cells, i0 + di, base + 1 + h, k0 + dk, FLAME, rng)
    write_layer(scenery, "isle_campfire", cells)
    lo, hi = base - 2, base + 10
    print("flames: %d cells; region box y %.2f..%.2f" % (
        sum(1 for c in cells.values() if c[0] == FLAME), lo * 0.1 - 51.2, hi * 0.1 - 51.2))


if __name__ == "__main__":
    main()
