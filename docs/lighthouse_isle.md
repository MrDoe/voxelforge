# LighthouseIsle

LighthouseIsle is the second world that ships with Voxelforge: a tropical
island with a beach, a jungle, a volcano, a lighthouse and buildings you can
walk into. This page describes what is on the island, how each part was made,
and how to rebuild it.

```sh
./build/voxelforge --scenery LighthouseIsle
```

You can also pick it in the **World** section. Like any switch, that makes
it the default for the next start.

- south: the **beach** — a wide gentle ramp to a shallow sand shelf (kept
  under 0.55 m of water near shore so the bed stays light sand: turquoise
  over the shelf, dark rock beyond the drop-off);
- the dune line behind the beach is grass at SHADING level only (terrain
  mats 0/1 → `applyFlora` blades; voxel small plants are banned — the
  photo-card pass is the geometric successor);
- west meadow: the **cottage pad** (flat, 2.2 m) with a gravel footpath to
  the beach; barn to the NE and a tower windmill on the SE meadow;
- a **volcanic cone** at the N (heightfield, rocky flanks, small crater);
- **caves**: the v2.0 cave mesa (a ring-built ellipsoidal rock shell with a
  walk-in sea cave + skylight) was REMOVED on the user's order 2026-11-19
  ("what is this ugly dome? remove it!") — a smooth ellipsoid on a flat
  plate reads as a lentil no matter how weathered the boulder skirt is. The
  walk-in-cave CONTRACT it proved (cave air must sit above the column top
  AND stay connected to the outside, or the field flood-fills it solid) is
  kept in `.opencode/wiki/concepts/lighthouse-isle.md` for a future
  cliff-hewn cave; the dry "waterfall" chute went with it (falling water
  has no representation on the fixed plane anyway). Refinement the same
  day: **caves and stones ARE allowed inside the terrain file** (natural
  features) — the ban is only on building/prop supports (pads, carved
  dishes, structures-as-landscape). Codified in the `scenery-generation`
  skill.
- a **cenote** (blue hole, −1.6 m dish the plane fills) and a rock-rimmed
  **tidal pool** on the beach flat;
- the east **headland**: a steep rocky knoll flattened at the top for the
  **lighthouse** — banded tower with an OPEN archway (doors cannot be
  articulated yet, so every door is modeled open), a spiral stair winding
  the hollow core, a gallery, and a mat-10 lantern whose light is derived
  from the emissive voxels (authored manifest `lights` are ignored)
- a **dense jungle** (~44 trees: banyan/beech/oak/alder/birch + pines on
  the cone, split across `isle_forest` + `isle_jungle` because one
  `write_object` call caps at 200k voxels) and ~25 **coconut palms**
  (ringed S-curve trunks, arching fronds, coconuts) — solid-canopy voxel
  geometry;
- **walk-in interiors**: the house, barn and windmill import in `--shell`
  mode (hollow) and carry furniture in `isle_interiors` (rug, hearth with
  an ember fire, table + stools, bed, chest, shelf, hanging lamps; hay,
  barrels and crates in the barn; flour sacks, wallot gear and a ladder in
  the windmill). Doors cannot be articulated yet, so **every door is
  authored OPEN** (user directive 2026-11-19): `tools/isle_opendoor`
  deletes the door-panel cells through the (rotated!) wall — the opening is
  what keeps the hollow interior from being flood-filled solid, so a closed
  shell would silently render as a solid block. The lighthouse has its own
  open arch + spiral stair; the cave mesa its open arch + skylight.

## Changes made for Castaway

These replace older statements below where they differ.

- The **sailing ship** lies far out to the south-east, and the sea runs on to
  the horizon.
- The **lighthouse** follows a reference picture: banded stone and brick, door
  surround, window slits, corbelled gallery, glazed lantern and a rocky knoll,
  with the spiral stair and lantern room inside. It is built in two parts, see
  [Rebuilding the lighthouse](#rebuilding-the-lighthouse-and-the-wind-pump).
- The **wind pump** also follows a reference picture: a timber lattice tower on
  stone blocks, a rusty drive pipe to the generator house, and a wheel that is
  broken (as in the picture) until the cog is fitted. The building beside it
  comes from `tools/isle_genhouse.py`.
- **Animals** (`tools/isle_micro.py`): sheep, goats, crabs and flying gulls.
- **Lamps** are iron lanterns: three are micro objects (one by the lighthouse
  path, one on the wall beside the barn door, one on the jetty post), the rest
  are small voxel lanterns (`tools/isle_lanterns.py`). They glow and cast light;
  the game switches them.
- The **house and barn** wear their own textures (tiles, plaster with a timber
  frame, thatch, boards, stone; `tools/isle_building_textures.py`), and a
  larger **upper house** on the barn roof holds a bedroom, reached by a stair
  from the barn floor. `tools/isle_buildings.py` builds all of it from the
  imported shells, clears trees that grew through the walls and closes the
  corner where the cottage reaches into the barn.
- **Grass** sways in the wind (the manifest's `wind` key).
- **The camp** in the open meadow beside the gravel path, away from the trees: a fire pit (stone ring, logs
  and a spit; `tools/isle_campfire.py`, flames switched by the game's `campfire`
  region), a chopping block with an axe beside it, two corn plants, and a coil of
  rope by the rowboat (the props come from `tools/isle_micro.py`). West of the cottage
  stand a raised vegetable bed (`tools/isle_vegbed.py`; carrots, cabbage and herbs as props)
  and the corn; the cook's recipe book lies on the kitchen table. See
  [Game mode](game.md).
- The **rowboat** lies on the grass by the shore; the bedroom at the volcano is
  disabled in the manifest.
- A broad **beach** runs all round the island and carries breaking waves (the
  water shader); the **volcano** has gullies, buttresses and a jagged rim.
- The game's **sounds, music and speech** are in `audio/`
  ([credits](../scenery/LighthouseIsle/audio/CREDITS.md)).

The game itself is described in [Game mode](game.md).

## What is procedural vs mesh


The island is about 72 × 56 m (radius) and sits on the world's fixed water
plane (`WATER_LEVEL = -0.9` m). Any terrain below that level is sea, so the
ocean needs no special handling.

| Area | What you'll find |
|---|---|
| forest (trees), palms, lighthouse, jetty, cave mesa, rocks, driftwood | procedural voxels (`tools/isle_nature.py`, `vf_mcp write_object`) |
| building interiors (furniture) | procedural voxels (`tools/isle_interiors.py`), placed from the imported shell's measured bounds; open doorways cut with `bin/isle_opendoor --box`; two warm lights authored into the cave via `add_light` (manifest `lights`) |
| grass, marram dunes, undergrowth | **never voxel geometry** (2026-11-19 user directive): the terrain material bands (0/1) drive the shading-level `applyFlora` micro-layer today, and the photo-card pass (render bit 13, in development) owns ground cover next. The first authored version shipped voxel tufts/reeds/undergrowth — removed. |
| house, barn, sailing ship, rowboat | **CC0 Quaternius meshes** through the repo's own converter `vf_mesh2vox` (`--shell` for anything with an interior: 1-voxel skin, hollow; OBJ MTL `Kd` → nearest palette material — the mapping depends on the palette the importer was built with, so `isle_meshes.sh` ends with a `--remap 10,16` safety net against red roofs nearest-matching emissive ember on older palettes; `--stats` shows the material histogram). Sources: `assets/models/isle_*.{obj,mtl}`, provenance in `scenery/LighthouseIsle/meshes/LICENSE.txt`. Staging: `tools/fetch_isle_meshes.py` (gdown against the public Drive folders), import: `isle_meshes.sh`. `vf_mesh2vox` writes NO `meshSource` manifest tag, so the OBJ pair + this table ARE the source of truth — re-run `isle_meshes.sh` after any re-bake to regenerate the layers deterministically. |


**Doors are always open.** Voxelforge can't animate doors yet, and a closed
building would be filled solid when the world loads (inside air must connect
to the outside). So every door is modelled as an opening.
`scenery/LighthouseIsle/bin/isle_opendoor` cuts the door cells out of the
imported walls.

## How each part was made

| Part | Method |
|---|---|
| terrain | `tools/isle_gen.cpp`, compiled standalone by `bake.sh` (not part of the CMake build) |
| lighthouse, jetty, rocks, driftwood | procedural voxels from `tools/isle_nature.py` via `vf_mcp write_object` |
| trees and palms (`isle_forest`, `isle_jungle`, `isle_palms`, `isle_barn_tree`) | `tools/isle_trees.py`, at the spots listed in `tools/isle_trees.txt` (see [Rebuilding the trees](#rebuilding-the-trees)) |
| furniture | procedural voxels from `tools/isle_interiors.py`, placed using the measured bounds of each imported building |
| house, barn, sailing ship, rowboat | CC0 meshes by Quaternius, converted with `vf_mesh2vox` (`--shell` for anything with an interior). Sources are in `assets/models/isle_*.{obj,mtl}`, and licence details in `scenery/LighthouseIsle/meshes/LICENSE.txt`. `tools/fetch_isle_meshes.py` downloads them and `isle_meshes.sh` imports them. |
| grass and ground cover | **never voxels.** Terrain materials 0 and 1 drive a shader-level grass layer (`applyFlora`), and photo cards handle ground cover. |

The mesh importer maps each OBJ material colour to the nearest palette entry.
`isle_meshes.sh` then remaps two unwanted matches with `isle_opendoor --remap`:
material 10 (glowing ember) becomes 16, and material 22 (wet soil) becomes 7
(roof shingles). The importer records no mesh source in the manifest, so the
OBJ files plus `isle_meshes.sh` are the source of truth. Re-run the script
after a re-bake.

## Looks and textures

The island uses its own beach-sand and coastal-cliff textures through its
manifest's `textures` table (scenery-local textures win over the shared
library). It also uses the grass micro-layer, wet shoreline soil, light
through leaves, and the glowing lantern.

For the best-looking render:

```sh
VF_RENDER_FLAGS=10751 VF_AUTOEXPOSE=1 VF_LINEAR_FX=1 \
  ./build/voxelforge --scenery LighthouseIsle
```

Several bound textures are 2K ambientCG photos, downscaled to 512 and made
seamless with `tools/prepare_texture.py`. Each passed `tools/check_texture.py`
(bark, plaster, gravel, moss, two rocks, wood, roof planks). Comparison renders
are in `tests/screenshots/isle_*`.

## Rebuilding the lighthouse and the wind pump

Close the game first. The meshes are not part of `bake.sh`.

```sh
export VF_SCENERY=LighthouseIsle
python3 tools/isle_nature.py --only isle_lighthouse   # walls, stairs, rocks (voxels)
python3 tools/isle_lanterns.py --only isle_lighthouse # the stairwell lanterns
python3 tools/isle_lighthouse.py                      # masonry, gallery, lantern (meshes)

python3 tools/isle_nature.py --only isle_windmill     # the stone feet (voxels)
python3 tools/isle_micro.py isle_windmill_rotor isle_windmill_rotor_broken
python3 tools/isle_windpump.py                        # tower and drive pipe (meshes)
```

If the layout in `tools/isle_nature.py` moves, `lighthouse_info()` gives the new
positions for `game.json` (the stair lamps, the great lamp, its generator).
The generator house is rebuilt with `tools/isle_genhouse.py`, followed by
`tools/isle_lanterns.py --only isle_genhouse`. Its rust is in the six
`textures/isle_steam_*.png` the script draws; moss is the texture of slot 18 laid
over the same cells, and the hanging tufts are leaf cards that
`tools/isle_trees.py` writes (run it too after changing the roof). The script's
layer writer rounds micro positions in `world.json`; keep a copy and put it back.

The lighthouse's brick is material slot 23 (`textures/isle_lh_brick.png`), which
`isle_lighthouse.py` draws; the gravel path, which used that slot, now uses
slot 4 with the same picture.

## The cottage kitchen

`python3 tools/isle_kitchen.py` (with `VF_SCENERY=LighthouseIsle`) writes the
two micro objects `isle_kitchen_bench` and `isle_kitchen_barrel` and their lines
in `world.json`. Do not run `isle_cottage.py` just for the kitchen: it rewrites
the whole world file.

## Rebuilding the trees

Close the game first.

```sh
export VF_SCENERY=LighthouseIsle
python3 tools/make_tree_cards.py   # only after changing the leaf or bark pictures
python3 tools/isle_trees.py
```

Each tree is made of two things:

- **World voxels**: thin cores inside the trunk and the thick limbs (collision
  and shadows), and a few shade leaves inside the crown. Shade leaves wear
  texture slot 57 (`kShadowOnlyTex`), so they cast shadows but are not drawn.
- **Cards** in `tree_cards.bin`: everything one sees. Leaf sprays, palm frond
  lengths and rounded bark. `world.json` names the file and the card pictures
  in `treeCards`.

Run it again after `tools/isle_barn.py`, which writes the plain voxel version of
the crown that shades the barn front. The script replaces its four layers, so
hand edits to them are lost. A palm or trunk near a walked path can block the
walker; `ninja -C build check` walks the shore path to the backpack.

Limits: the cards cast no shadows of their own, do not react to digging or to
the editor, and are not drawn with textures off (`VF_TEXTURES=0`).
`tools/tree_gen.cpp` (`vf_trees`) is no longer used by this island.

## The reef

South of the island the sea bed falls from about 2 to 5.5 m below the surface towards the world's edge.
Over the last 9 m before every edge it drops on to 7 m (`tools/isle_gen.cpp`), except under the reef, which stands
on the old bed. `game.json` `player.maxDive` and `swimLimit` keep the diver short of both.
`tools/isle_reef.py` authors the reef there (stages `reef`, `fish`, `world`; `world` replaces the reef's entries in
`world.json` and keeps every other entry's text):

- a **channel of sand** at x = -8 running down the slope, swum from the beach outwards, between two **walls** of
  twelve stretches (`micro/isle_reef_N.vxw`, 0.03 m cells): blue and green sponges, leaf corals and bushes west, red
  tables, roses and anemones east. Their places are noted in `micro/isle_reef_places.json`;
- three **sea grass** meadows (`isle_seagrass_N`) on the shelf;
- **fish**, each its own file, facing +Z, moving by `swim RADIUS SPEED START_DEG BOB`: a school of black, white and
  yellow banner fish, clownfish, orange anthias, chromis, angelfish, a grouper, a turtle, a ray and a shark. The
  body of a fish is eight cells thick (a thinner one traces black).

**Surface patterns.** A cell may carry a pattern that the micro shader draws on it (`microPattern`,
micro_shade.glsl): 1 brain ridges, 2 polyps, 3 pores, 4 grain, 5 veins. The generator sets it (`Cells.pattern`); it
is the eighth column of the cell file and travels in the `.vxw` record's reserved byte as 240 + number.

**The sea from inside** (shaders): blue water that takes red first (`underwaterFog`), the surface with Snell's window
(`seaUnderside`; nothing above the water is drawn to a diver - every drawing pass cuts at the water level),
shafts of light and drifting specks (`post.comp`, only while the camera is in the sea, render flag 65536), the bed as
pale rippled sand (`splat.frag`). Nothing wholly under water casts a sun shadow, and submerged objects are not shadow
tested; near the eye they are lit a little warm, as by a diver's lamp.

## Re-baking

`./scenery/LighthouseIsle/bake.sh` — recompiles isle_gen (standalone),
re-bakes terrain, re-stages textures (cached), re-authors nature layers and
mesh layers. The baker preserves `ai_edits` and every foreign authored
layer exactly like the hamlet's. Every headless authoring run must keep
`VF_SCENERY=LighthouseIsle` exported and `VF_OVERLAY_PATH` pointed at a
temp file (AGENTS.md overlay rules).

A full re-bake has **not** been verified since the Castaway changes. Some of them
were made directly to layer files or the manifest (the lighthouse-barn path was
re-laid, stray voxels were removed from `ai_edits`, the ship and rowboat are
moved with their manifest `pos`), so check `git diff` before keeping a re-bake.
`isle_meshes.sh` ends by dressing the house and barn and building the lanterns
(`isle_building_textures.py`, `isle_buildings.py`, `isle_lanterns.py`).

```sh
./scenery/LighthouseIsle/bake.sh
```

For headless authoring runs, keep `VF_SCENERY=LighthouseIsle` exported and
point `VF_OVERLAY_PATH` at a temporary file. More background, including the
rules for a future walk-in sea cave, is in
`.opencode/wiki/concepts/lighthouse-isle.md`.

