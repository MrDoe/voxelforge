#!/bin/sh
# Rebuild Sophia's openable mouth into micro/sophia.glb from the Blender scene.
# The previous model is kept as sophia.glb.bak-prev.
set -eu
cd "$(dirname "$0")/.."
M=scenery/LighthouseIsle/micro
T=$(mktemp -d)
env PATH=/usr/bin:/bin blender -b "$M/sophia.blend" --python tools/blender_sophia_mouth.py -- "$T/rigged.glb"
python3 tools/mouth_cut.py "$T/rigged.glb" "$T/cut.glb"
cp "$M/sophia.glb" "$M/sophia.glb.bak-prev"
cp "$T/cut.glb" "$M/sophia.glb.tmp" && mv "$M/sophia.glb.tmp" "$M/sophia.glb"
echo "built $M/sophia.glb"
