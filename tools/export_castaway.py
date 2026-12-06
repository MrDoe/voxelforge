#!/usr/bin/env python3
"""Bring the public game repository (Castaway) up to date with this checkout.

    python3 tools/export_castaway.py [--dest ~/code/Castaway] [--dry-run]

The Castaway repository holds only what the game needs to build and run: the engine
sources, shaders, the LighthouseIsle scenery and the assets it uses, without the editor's
tests, notes, reference pictures and other worlds. This copies the COMMITTED state of
this checkout (git ls-files, so scratch files never travel) into it:

  - src, shaders, external: all of it
  - scenery/LighthouseIsle: all of it except refs/, brief.md and check.json
  - assets: the files the destination already has, the fonts, the foliage cards and the
    textures the scenery's world.json names
  - tools: the files the destination already has
  - CMakeLists.txt, play.sh: without the test and texture targets
  - files that no longer exist here are removed there

It leaves docs, README.md, LICENSE.md and THIRD_PARTY.md of the destination alone: they
are written for the players.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENERY = "scenery/LighthouseIsle"
SCENERY_SKIP = ("scenery/LighthouseIsle/refs/", "scenery/LighthouseIsle/brief.md",
                "scenery/LighthouseIsle/check.json")


def tracked(repo, *paths):
    out = subprocess.run(["git", "ls-files", "-z", *paths], cwd=repo, capture_output=True, check=True).stdout
    return sorted(p for p in out.decode().split("\0") if p)


def textures_named(world_json):
    """Texture files world.json binds, as the names it gives."""
    with open(world_json, encoding="utf-8") as fh:
        world = json.load(fh)
    names = {t["file"] for t in world.get("textures", []) if "file" in t}
    return names


def cmake_for_castaway(text):
    """The engine's CMakeLists without the test suite and the texture generator."""
    text = re.sub(r"# ---- tests -+\n.*?USES_TERMINAL\)\n\n", "", text, flags=re.S)
    text = re.sub(r"# ---- material textures -+\n.*?COMMENT \"gen_textures\.py[^\n]*\n", "", text, flags=re.S)
    return text.rstrip("\n") + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dest", default=os.path.expanduser("~/code/Castaway"))
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    dest = os.path.abspath(a.dest)
    if not os.path.isdir(os.path.join(dest, ".git")):
        sys.exit("not a repository: " + dest)
    if subprocess.run(["git", "status", "--porcelain", "--untracked-files=no"], cwd=ROOT, capture_output=True,
                      text=True).stdout.strip():
        sys.exit("this checkout has uncommitted changes: commit first, the export takes the committed state")

    have = set(tracked(dest))
    want = {}   # destination path -> source path
    for p in tracked(ROOT, "src", "shaders", "external"):
        want[p] = p
    for p in tracked(ROOT, SCENERY):
        if not p.startswith(SCENERY_SKIP):
            want[p] = p
    # assets: what the destination has, the fonts and cards, and the textures the world binds
    here = set(tracked(ROOT, "assets"))
    named = textures_named(os.path.join(ROOT, SCENERY, "world.json"))
    for p in here:
        keep = (p in have or p.startswith("assets/fonts/") or p.startswith("assets/textures/cards/") or
                (p.startswith("assets/textures/") and p[len("assets/textures/"):] in named))
        if keep:
            want[p] = p
    for p in tracked(ROOT, "tools"):
        if p in have or p in ("tools/package_castaway.sh", "tools/export_castaway.py"):
            want[p] = p
    for p in ("play.sh",):
        if p in have:
            want[p] = p

    copied = removed = 0
    for dst, src in sorted(want.items()):
        s, d = os.path.join(ROOT, src), os.path.join(dest, dst)
        if os.path.isfile(d) and open(s, "rb").read() == open(d, "rb").read():
            continue
        copied += 1
        if not a.dry_run:
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy2(s, d)
    cmake = cmake_for_castaway(open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read())
    d = os.path.join(dest, "CMakeLists.txt")
    if not os.path.isfile(d) or open(d, encoding="utf-8").read() != cmake:
        copied += 1
        if not a.dry_run:
            with open(d, "w", encoding="utf-8") as fh:
                fh.write(cmake)
    managed = ("src/", "shaders/", "external/", SCENERY + "/", "assets/", "tools/")
    for p in sorted(have):
        if p.startswith(managed) and p not in want:
            removed += 1
            if not a.dry_run:
                os.remove(os.path.join(dest, p))
    print("%s: %d files written, %d removed (%d in all)" % ("dry run" if a.dry_run else "done", copied, removed, len(want)))


if __name__ == "__main__":
    main()
