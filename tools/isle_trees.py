#!/usr/bin/env python3
"""Grow the island's trees (isle_forest, isle_jungle) from tools/isle_trees.txt.

    ninja -C build vf_trees vf_mcp
    python3 tools/isle_trees.py [--scenery DIR]

The trees are grown by tools/tree_gen.cpp, the generator of the hamlet's stand:
branches come from competition for space, leaves sit in small clusters on them.
Each line of the list keeps one tree's spot, kind, height and crown.

Afterwards whatever reaches into the barn is cleared away, as tools/
isle_buildings.py does, and the world file keeps its layout. Palms are not
touched. Run with the game closed.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import isle_buildings as buildings  # noqa: E402

SITES = os.path.join(ROOT, "tools", "isle_trees.txt")


def load_sites():
    layers = {}
    with open(SITES, encoding="utf-8") as fh:
        for line in fh:
            if not line.strip() or line.startswith("#"):
                continue
            layer, rest = line.split(None, 1)
            layers.setdefault(layer, []).append(rest.strip())
    return layers


def parsed(text):
    return json.loads("\n".join(l for l in text.split("\n")
                                if not l.lstrip().startswith("//")))


def same(a, b):
    if isinstance(a, dict) and isinstance(b, dict):
        return set(a) == set(b) and all(same(a[k], b[k]) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(map(same, a, b))
    if isinstance(a, (int, float)) and not isinstance(a, bool):
        return isinstance(b, (int, float)) and abs(a - b) < 1e-4
    return a == b


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default="LighthouseIsle")
    args = ap.parse_args()
    scenery = os.path.join(ROOT, "scenery", args.scenery)
    manifest = os.path.join(scenery, "world.json")
    with open(manifest, encoding="utf-8") as fh:
        before = fh.read()
    env = dict(os.environ, VF_SCENERY=args.scenery)

    for layer, trees in sorted(load_sites().items()):
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
            f.write("\n".join(trees) + "\n")
        p = subprocess.run([os.path.join(ROOT, "build", "vf_trees"), "--sites",
                            f.name, "--out", layer], cwd=ROOT, env=env,
                           capture_output=True, text=True, timeout=900)
        os.unlink(f.name)
        if p.returncode:
            sys.exit("vf_trees failed for %s:\n%s" % (layer, (p.stdout + p.stderr)[-2000:]))
        print(p.stdout.strip().split("\n")[-1])

    def load(name):
        return buildings.to_cells(buildings.read_layer(
            os.path.join(scenery, name + ".vxw")))

    barn = load("isle_barn")
    floor = buildings.world(min(k[1] for k in barn))
    top = buildings.world(max(k[1] for k in barn))
    buildings.clear_vegetation(scenery, [(buildings.frame_of(barn, floor), floor, top)])

    # the layer writers re-format the world file; put its own layout back
    with open(manifest, encoding="utf-8") as fh:
        after = fh.read()
    if same(parsed(before), parsed(after)):
        with open(manifest, "w", encoding="utf-8") as fh:
            fh.write(before)
    else:
        print("note: the world file changed in more than layout; kept as written")


if __name__ == "__main__":
    main()
