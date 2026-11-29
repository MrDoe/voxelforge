---
title: Volcano relief — v4 profile, v5 ridged erosion, and a stone material that actually exists
tags: [lighthouse-isle, volcano, terrain, materials, textures, bake, measurement]
sourceRefs: [tools/isle_gen.cpp, scenery/LighthouseIsle/world.json, scenery/LighthouseIsle/bake.sh, tools/isle_textures.py, tools/gen_textures.py, tools/prepare_texture.py, tools/check_texture.py]
lastReviewed: 2026-11-29
---

# Volcano relief (LighthouseIsle)

The cone lives in `tools/isle_gen.cpp::terrainHeightAt` as
`volcanoBodyV4`, with `volcanoBodyV3` kept **verbatim** as the height
reference under user-placed content (`volcanoProtect` rectangles on the SW
flank: the cave bedroom shell, its dripstones, the hut/stair column). The v4
mix is exact inside those footprints and feathers over 1.8 m, so a relief
change can never move a placed object.

## v5: why v4 still read as a smooth bell

v4 had the right *shape* — concave flanks, a jagged rim, a breach and lava
channel — but its noise terms were ~0.45 m on a 12 m cone, so the analytic
profile dominated. v5 adds, applied only to the v4 branch:

- **ridged multifractal erosion** (`1 - |2·fbm - 1|`, two octaves) that cuts
  sharp ribs and ravines instead of rounded fbm hills;
- **deeper gullies** (`1.9 + 1.0·smoothstep(downslope)` m, up from 1.25 m);
- **radial buttresses** between the gullies (a `sin(17·angle)` rib term,
  attenuated by the gully strength);
- **serrated rim** and a **coarse talus/apron** at the foot.

Measured on the baked heightmap (`heightmap.png`, meters `[-8,24]`):

| metric | value |
|---|---|
| texels changed >1 mm | 3.39 % |
| max height change | 4.12 m |
| cone-crop mean abs Laplacian (roughness) | 0.006 → **0.069 (11.7×)** |
| outside-cone changed >1 mm | 0.137 %, max 0.42 m |

## Materials: use a free slot, not the steam slots

An earlier v4 draft defined `kMatBasalt = 24 … kMatLava = 27`, but slots
**24-30 are bound to the steam-machine textures** in
`scenery/LighthouseIsle/world.json` (25 plate, 26 brass, 27 iron, 28 copper,
29 roof, 30 floor). The constants were also unused by `isleMat`.

The island now uses **material 35**, a free palette placeholder
(`kPaletteN = 57`, `TexAtlas::kLayers = 62`), so the binding is **data-only**:
one `{"file": "textures/isle_volcanic_stone.png", "mat": 35, "scale": 0.60}`
entry in the manifest. No palette, GLSL or atlas-layer change is needed, and a
textured material ignores the grey placeholder colour. `isleMat` paints the
edifice with 35, the crater lava lake with emissive 9 (confined inside), and
feathers the apron into light rock 5.

Verified in the baked `landscape.vxw`: **141,164 mat-35 records** and
**1,820 mat-9 records**.

## The stone texture

ComfyUI on this machine cannot start (`comfy_aimdo` missing, no torch in its
venv) and both hosted image providers were out of credits. The working local
path was a scratch venv inheriting `bark-venv`'s torch and installing
`diffusers`, then SDXL (`Juggernaut-XL-v9.safetensors`) at 1024², 28 steps,
4 seeds. All four candidates passed after `prepare_texture.py`; seed 303 won on
detail (grad 7.92, Laplacian 20.25).

Gate: `python3 tools/check_texture.py --material volcanic_stone FILE` →
`seam 0.99x, light 0.31x, stamp 10 %, identity 0`. The final PNG is
`scenery/LighthouseIsle/textures/isle_volcanic_stone.png`.

## Bake hazards found while landing this

- **`bake.sh terrain` was not terrain-only.** The argument only skipped the
  compiler; it still ran the texture, nature and mesh stages, so a
  "terrain" run re-authored `isle_forest`, `isle_jungle`, `isle_interiors`,
  `isle_barn` and `isle_sailing` and rewrote the manifest. Fixed: the script
  exits right after the terrain bake for `terrain`.
- **`tools/isle_textures.py` replaced the whole `textures` table** with its
  hardcoded list, dropping the steam slots and the new mat 35. Fixed: it now
  **merges** — only materials with no existing binding are appended.
- **`isle_gen` rewrote the manifest even when nothing changed**, reordering
  layers and reformatting fields the writer does not own. Fixed: if the
  existing manifest already lists every generated layer, it is left untouched.

Cross-refs: [[concepts/lighthouse-isle]], [[concepts/sceneries]],
[[concepts/texture-conformance]], [[concepts/night-sea-mist]].
