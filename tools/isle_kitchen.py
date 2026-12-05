#!/usr/bin/env python3
"""The cottage's kitchen: a stone stove, a worktop, shelves with pots and jugs
along the east wall, and a water barrel in the back corner.

    python3 tools/isle_kitchen.py [--scenery DIR]

Writes the micro objects isle_kitchen_bench and isle_kitchen_barrel and their
two lines in world.json (the rest of that file is left as written). The barrel
and the table are used through game.json "barrel" and "table".
"""
import argparse
import json
import os
import sys

sys.dont_write_bytecode = True
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import isle_barn as barn  # noqa: E402
from isle_cottage import FLOOR, IRON, STONE, TILE, TIMBER, WALNUT, WALL, WHITE, X1, Z0, wb  # noqa: E402

WALL_X = X1 - WALL                  # the east wall's inner face
BARREL = (-14.84, -3.92)            # x, z of the barrel's middle


def pot(x, z, y, r, h, mat):
    """A round-bellied pot out of three boxes each way."""
    return [wb(x - r, x + r, y + 0.02, y + h - 0.03, z - r * 0.6, z + r * 0.6, mat),
            wb(x - r * 0.6, x + r * 0.6, y + 0.02, y + h - 0.03, z - r, z + r, mat),
            wb(x - r * 0.75, x + r * 0.75, y, y + h, z - r * 0.75, z + r * 0.75, mat)]


def bench():
    s = []
    # the stove in the front corner, with its pipe up to the ceiling
    z0, z1 = Z0 + WALL + 0.02, -8.0
    x0 = WALL_X - 0.62
    s += [wb(x0, WALL_X, FLOOR, FLOOR + 0.74, z0, z1, STONE),
          wb(x0 - 0.04, WALL_X, FLOOR + 0.74, FLOOR + 0.8, z0, z1 + 0.04, IRON),
          wb(x0 - 0.012, x0, FLOOR + 0.18, FLOOR + 0.5, z0 + 0.18, z0 + 0.52, IRON),
          wb(WALL_X - 0.24, WALL_X - 0.06, FLOOR + 0.8, 4.66, z0 + 0.06, z0 + 0.24, IRON)]
    s += pot(x0 + 0.24, z0 + 0.42, FLOOR + 0.8, 0.13, 0.17, IRON)
    # the worktop under the window
    a, b = -7.9, -6.2
    s += [wb(WALL_X - 0.52, WALL_X, FLOOR + 0.76, FLOOR + 0.82, a, b, WALNUT)]
    for z in (a + 0.02, (a + b) / 2, b - 0.08):
        s.append(wb(WALL_X - 0.5, WALL_X - 0.44, FLOOR, FLOOR + 0.76, z, z + 0.06, TIMBER))
    s.append(wb(WALL_X - 0.5, WALL_X, FLOOR + 0.28, FLOOR + 0.32, a, b, TIMBER))
    s += pot(WALL_X - 0.26, -7.6, FLOOR + 0.82, 0.14, 0.15, TILE)
    s += pot(WALL_X - 0.22, -6.55, FLOOR + 0.82, 0.09, 0.26, WHITE)
    s += pot(WALL_X - 0.28, -7.2, FLOOR + 0.32, 0.15, 0.2, TILE)
    s += pot(WALL_X - 0.28, -6.6, FLOOR + 0.32, 0.12, 0.24, TILE)
    s.append(wb(WALL_X - 0.42, WALL_X - 0.1, FLOOR + 0.82, FLOOR + 0.845, -7.15, -6.85, TIMBER))
    # two shelves between the windows
    for y in (FLOOR + 1.34, FLOOR + 1.78):
        s.append(wb(WALL_X - 0.2, WALL_X, y, y + 0.03, -6.85, -5.35, TIMBER))
        for z in (-6.78, -5.46):
            s.append(wb(WALL_X - 0.18, WALL_X, y - 0.12, y, z, z + 0.03, IRON))
    for k, z in enumerate((-6.65, -6.3, -5.95, -5.6)):
        s += pot(WALL_X - 0.11, z, FLOOR + 1.37, 0.065, 0.14 + 0.05 * (k % 2),
                 (TILE, WHITE, TILE, WHITE)[k])
    for z in (-6.5, -6.1, -5.7):
        s += pot(WALL_X - 0.11, z, FLOOR + 1.81, 0.08, 0.09, WHITE)
    return s


def barrel():
    x, z = BARREL
    s = pot(x, z, FLOOR, 0.27, 0.82, WALNUT)
    for y in (FLOOR + 0.09, FLOOR + 0.66):
        s += [wb(x - 0.285, x + 0.285, y, y + 0.05, z - 0.17, z + 0.17, IRON),
              wb(x - 0.17, x + 0.17, y, y + 0.05, z - 0.285, z + 0.285, IRON)]
    s.append(wb(x - 0.19, x + 0.19, FLOOR + 0.82, FLOOR + 0.84, z - 0.19, z + 0.19, IRON))
    return s


def line_of(entry):
    out = ""
    for k, v in entry.items():
        sep = ",  " if k in ("pos", "rotZ") else ", "
        out += (sep if out else "") + json.dumps(k) + ": " + json.dumps(v)
    return "    { " + out + " }"


def with_layers(text, entries):
    """The world file with these layers' lines added or replaced."""
    lines = text.split("\n")
    first = next(i for i, l in enumerate(lines) if '"layers": [' in l) + 1
    last = next(i for i in range(first, len(lines)) if lines[i].startswith("  ]"))
    rows = [l.rstrip().rstrip(",") for l in lines[first:last]]
    for e in entries:
        hit = [i for i, l in enumerate(rows) if '"name": "%s"' % e["name"] in l]
        if hit:
            rows[hit[0]] = line_of(e)
        else:
            rows.append(line_of(e))
    lines[first:last] = [r + "," for r in rows[:-1]] + [rows[-1]]
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    scenery = os.path.abspath(ap.parse_args().scenery)
    entries = []
    for name, solids, voxel in (("isle_kitchen_bench", bench(), 0.02),
                                ("isle_kitchen_barrel", barrel(), 0.02)):
        entry = barn.write_micro(scenery, name, solids, voxel)
        entry["behaviour"] = "baked indoors"
        entries.append(entry)
    path = os.path.join(scenery, "world.json")
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    out = with_layers(text, entries)
    json.loads(out)
    with open(path + ".tmp-kitchen", "w", encoding="utf-8") as fh:
        fh.write(out)
    os.replace(path + ".tmp-kitchen", path)


if __name__ == "__main__":
    main()
