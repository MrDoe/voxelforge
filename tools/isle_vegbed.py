#!/usr/bin/env python3
"""LighthouseIsle's vegetable bed beside the cottage (game.json "recipe" and the
carrot, cabbage and herb items): a raised bed with a plank frame and furrowed
soil, west of the cottage on the terrace's low ground.

    python3 tools/isle_vegbed.py

Writes scenery/LighthouseIsle/isle_vegbed.vxw through `vf_mcp write_object`; the
plants are the micro props of game.json (tools/isle_micro.py). Prints the soil's
top height, which the props stand on.
"""
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isle_barn as barn  # noqa: E402  terrain heights
from isle_buildings import ROOT, index, write_layer  # noqa: E402

CENTRE = (-22.0, -5.5)       # the bed's middle (m); the props in game.json stand on it
SIZE = (3.0, 1.4)            # along x, along z (m)
SOIL, WOOD = 2, 38
TONE = {SOIL: (92, 62, 40), WOOD: (176, 138, 92)}


def put(cells, i, j, k, mat, rng, tone=None):
    r, g, b = tone or TONE[mat]
    d = rng.randint(-8, 8)
    cells[(i, j, k)] = [mat] + [max(0, min(255, c + d)) for c in (r, g, b)] + [0, 240, 0]


def main():
    scenery = os.path.join(ROOT, "scenery", "LighthouseIsle")
    cx, cz = CENTRE
    hx, hz = SIZE[0] / 2, SIZE[1] / 2
    ground = barn.ground_heights(scenery, cx - hx - 0.5, cx + hx + 0.5, cz - hz - 0.5,
                                 cz + hz + 0.5, 0.25)
    rng = random.Random(23)
    i0, i1 = index(cx - hx), index(cx + hx)
    k0, k1 = index(cz - hz), index(cz + hz)
    top = max(ground((i - index(cx)) * 0.1 + cx, (k - index(cz)) * 0.1 + cz)
              for i in range(i0, i1 + 1) for k in range(k0, k1 + 1)) + 0.2
    jtop = index(top)
    cells = {}
    for i in range(i0, i1 + 1):
        for k in range(k0, k1 + 1):
            floor = index(ground((i - index(cx)) * 0.1 + cx, (k - index(cz)) * 0.1 + cz))
            edge = i in (i0, i1) or k in (k0, k1)
            for j in range(floor - 1, jtop + 1):
                if edge:
                    put(cells, i, j, k, WOOD, rng)
                else:
                    put(cells, i, j, k, SOIL, rng)
            if edge:
                put(cells, i, jtop + 1, k, WOOD, rng)       # the frame stands a hand above the soil
            elif (k - k0) % 3 == 0:
                put(cells, i, jtop, k, SOIL, rng, (64, 42, 28))  # furrows
    for i, k in ((i0, k0), (i0, k1), (i1, k0), (i1, k1)):       # corner posts
        put(cells, i, jtop + 2, k, WOOD, rng)
    write_layer(scenery, "isle_vegbed", cells)
    print("soil top %.2f m; frame %d x %d cells" % (jtop * 0.1 - 51.2 + 0.1, i1 - i0 + 1, k1 - k0 + 1))


if __name__ == "__main__":
    main()
