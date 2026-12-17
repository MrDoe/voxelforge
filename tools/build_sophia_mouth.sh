#!/bin/sh
# Rebuild Sophia from the Blender scene: micro/sophia.glb (wet) and
# micro/sophia_dry.glb, both with the head the reference pictures show and the
# openable mouth. The previous model is kept as <name>.glb.bak-prev.
#   sh tools/build_sophia_mouth.sh [wet|dry]     (no argument: both)
# VF_FACE_PHOTOS / VF_WET_FACE_PHOTOS (front, left, right.jpg; the wet front
# from tools/sophia_face/wetfront.py) repaint the face colours; without them the
# saved micro/sophia_{dry,wet}_face.png are used.
# VF_HAIR_VIEWS overrides the dry-hair colour references; the studio stills are
# the default absolute-colour source (the older turn GIFs are a lighter look).
set -eu
cd "$(dirname "$0")/.."
M=scenery/LighthouseIsle/micro
T=$(mktemp -d)
hair_views=${VF_HAIR_VIEWS:-sfront3:sfront,sleft,sright}
# twice: her wet self (sophia.glb) and the same with dry hair (sophia_dry.glb)
for kind in "sophia:0" "sophia_dry:1"; do
    name=${kind%:*}
    dry=${kind#*:}
    case "${1:-both}:$dry" in wet:1 | dry:0) continue ;; esac
    if [ "$dry" = 0 ]; then photos=${VF_WET_FACE_PHOTOS:-}; else photos=${VF_FACE_PHOTOS:-}; fi
    # the dry model's face is coloured from the studio pictures (project.Pictures)
    studio=; [ "$dry" = 1 ] && studio=1
    VF_STUDIO_FACE=${VF_STUDIO_FACE-$studio} VF_DRY=$dry VF_HEAD=1 VF_FACE_PHOTOS=$photos PATH=/usr/bin:/bin blender -b "$M/sophia.blend" --python-exit-code 1 \
        --python tools/blender_sophia_mouth.py -- "$T/$name.rigged.glb"
    python3 tools/mouth_cut.py "$T/$name.rigged.glb" "$T/$name.cut.glb"
    if [ "$dry" = 1 ] && [ -f tools/sophia_face/model_landmarks.json ]; then
        # her head bent so its landmarks meet the studio pictures' (tools/sophia_face/
        # studio_landmarks.json); model_landmarks.json: the same points read off this
        # build's renders before the bend - read them anew if the head's build changes
        # (the wet model shares her head's shape, but its locks hide the ears: not yet)
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/studio_warp.py \
            "$T/$name.cut.glb" "$T/$name.warp.glb" tools/sophia_face/model_landmarks.json
        mv "$T/$name.warp.glb" "$T/$name.cut.glb"
    fi
    tripo=${VF_TRIPO-tools/sophia_face/refs/tripo_plain.glb}
    if [ "$dry" = 1 ] && [ -f "$tripo" ]; then
        # the Tripo model of her (no bones, no mouth, but her look): its face shape
        # and its texture onto hers (tripo_align.json places it; meshopt-decoded GLB)
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/tripo_shape.py \
            "$T/$name.cut.glb" "$T/$name.shape.glb" "$tripo"
        # her profile (nose, lips, the line under her chin) onto the studio profiles'
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/profile_fit.py \
            "$T/$name.shape.glb" "$T/$name.prof.glb"
        mv "$T/$name.prof.glb" "$T/$name.shape.glb"
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/tripo_bake.py \
            "$T/$name.shape.glb" "$T/$name.cut.glb" "$tripo" ${VF_TRIPO_MIX:---composite}
    fi
    if [ "$dry" = 1 ] && [ -n "$photos" ]; then
        # the dry hair's strands coloured from the studio pictures (needs torch + nvdiffrast)
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/hair_photo.py \
            "$T/$name.cut.glb" "$T/$name.hair.glb" "$photos" "$hair_views"
        mv "$T/$name.hair.glb" "$T/$name.cut.glb"
    fi
    if [ "$dry" = 1 ] && [ -f tools/sophia_face/ear_scan.npz ]; then
        # real ears (cut from the T-pose scan) in place of the built shells, fitted
        # to and painted from the studio profile pictures
        "${VF_FIT_PYTHON:-$HOME/.venvs/sophia-fit/bin/python}" tools/sophia_face/ear_swap.py \
            "$T/$name.cut.glb" "$T/$name.ears.glb"
        mv "$T/$name.ears.glb" "$T/$name.cut.glb"
    fi
    [ -f "$M/$name.glb" ] && cp "$M/$name.glb" "$M/$name.glb.bak-prev"
    cp "$T/$name.cut.glb" "$M/$name.glb.tmp" && mv "$M/$name.glb.tmp" "$M/$name.glb"
    echo "built $M/$name.glb"
done
