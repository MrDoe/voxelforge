#!/usr/bin/env python3
"""Turn the small wall lamps of LighthouseIsle from glowing blocks into lanterns.

    python3 tools/isle_lanterns.py [--scenery DIR]

Every lamp region of game.json whose glowing voxels fit in three cells is
rebuilt: a narrow glass (one cell wide, still the region's lit material, so the
game switches it as before) under an iron hood with a knob, on a small foot.
Iron only goes where nothing stands. Safe to run again.
"""
import argparse
import json
import math
import os
import re

from PIL import Image

from isle_buildings import HALF, ROOT, VOXEL, read_layer, to_cells, world, write_layer

IRON = 45                       # blackened iron: a darkened copy of the steam iron
IRON_FROM, IRON_TO = "textures/isle_steam_iron.png", "textures/isle_lantern_iron.png"
TONE = (40, 36, 34)


def cell_of(metres):
    """The cell the game finds at a place (game/dig.cpp cellOf)."""
    return int(math.floor((metres + HALF) / VOXEL))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default=os.path.join(ROOT, "scenery", "LighthouseIsle"))
    ap.add_argument("--only", help="change this layer alone, not the iron's picture or world.json")
    args = ap.parse_args()
    scenery = os.path.abspath(args.scenery)

    def load_json(name):
        with open(os.path.join(scenery, name), encoding="utf-8") as fh:
            return json.loads(re.sub(r"^\s*//.*$", "", fh.read(), flags=re.M))

    manifest_path = os.path.join(scenery, "world.json")
    with open(manifest_path, encoding="utf-8") as fh:
        manifest_text = fh.read()
    layers = {l["name"]: to_cells(read_layer(os.path.join(scenery, l["file"])))
              for l in json.loads(manifest_text)["layers"]
              if l.get("enabled", True) and not l["file"].startswith("micro/")
              and l["name"] != "landscape" and l.get("pos", [0, 0, 0]) == [0, 0, 0]}
    keep = args.only or None
    changed = set()
    for region in load_json("game.json")["regions"]:
        lit = region["lit"]
        lo = [cell_of(v) for v in region["min"]]
        hi = [cell_of(v) for v in region["max"]]
        for name, cells in layers.items():
            glow = [k for k, c in cells.items()
                    if c[0] == lit and all(lo[a] <= k[a] <= hi[a] for a in range(3))]
            if not glow or any(max(k[a] for k in glow) - min(k[a] for k in glow) > 2
                               for a in range(3)):
                continue            # not here, or a great lamp or a row of windows
            centre = [cell_of(0.5 * (region["min"][a] + region["max"][a])) for a in range(3)]
            x, y, z = centre
            # the glass: the middle cell, and the one under it if the box has it
            flame = [(x, y, z)] + ([(x, y - 1, z)] if y - 1 >= lo[1] else [])
            sample = cells[glow[0]]
            for k in glow:
                del cells[k]
            for k in flame:
                cells[k] = list(sample)
            # a hood over the glass with a knob, a foot under it; the sides
            # stay open so that the light is what one sees
            bottom, top = min(k[1] for k in flame) - 1, y + 1
            cage = [(x + dx, top, z + dz) for dx in (-1, 0, 1) for dz in (-1, 0, 1)]
            cage += [(x, top + 1, z), (x, bottom, z)]
            for k in cage:
                if k not in flame and not any(k in other for other in layers.values()):
                    j = ((k[0] * 7 + k[1] * 13 + k[2] * 5) % 7) - 3
                    cells[k] = [IRON, TONE[0] + j, TONE[1] + j, TONE[2] + j, 40, 160, 0]
            changed.add(name)
            print("%s: lantern in %s at %.2f %.2f %.2f"
                  % (region["id"], name, world(x) + 0.05, world(y) + 0.05, world(z) + 0.05))
    for name in sorted(changed):
        if keep in (None, name):
            write_layer(scenery, name, layers[name])
    if keep:
        return
    iron = Image.open(os.path.join(scenery, IRON_FROM)).convert("L")
    iron.point(lambda v: int(v * 0.42) + 6).convert("RGB").save(os.path.join(scenery, IRON_TO))
    # the writer rewrites the manifest in its own layout: put it back, with the
    # iron slot bound
    manifest = json.loads(manifest_text)
    manifest["textures"] = [t for t in manifest["textures"] if t.get("mat") != IRON]
    manifest["textures"].append({"file": IRON_TO, "mat": IRON, "scale": 0.5})
    # the ironwork of a lamp does not shadow its own light
    manifest.setdefault("lamps", {})["open"] = [IRON]
    with open(manifest_path, "w", encoding="utf-8") as fh:
        json.dump(manifest, fh, indent=1)


if __name__ == "__main__":
    main()
