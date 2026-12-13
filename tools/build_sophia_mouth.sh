#!/bin/sh
# Rebuild Sophia's openable mouth into micro/sophia.glb from the Blender scene.
# The previous model is kept as sophia.glb.bak-prev.
set -eu
cd "$(dirname "$0")/.."
M=scenery/LighthouseIsle/micro
T=$(mktemp -d)
# twice: her wet self (sophia.glb) and the same with dry hair (sophia_dry.glb)
for kind in "sophia:0" "sophia_dry:1"; do
    name=${kind%:*}
    VF_DRY=${kind#*:} PATH=/usr/bin:/bin blender -b "$M/sophia.blend" --python-exit-code 1 \
        --python tools/blender_sophia_mouth.py -- "$T/$name.rigged.glb"
    python3 tools/mouth_cut.py "$T/$name.rigged.glb" "$T/$name.cut.glb"
    [ -f "$M/$name.glb" ] && cp "$M/$name.glb" "$M/$name.glb.bak-prev"
    cp "$T/$name.cut.glb" "$M/$name.glb.tmp" && mv "$M/$name.glb.tmp" "$M/$name.glb"
    echo "built $M/$name.glb"
done
