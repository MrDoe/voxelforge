---
title: LighthouseIsle cottage loft — a walk-up upper floor with a bedroom and key
tags: [lighthouse-isle, interiors, gameplay, voxel-authoring, loft]
sourceRefs: [tools/isle_interiors.py, scenery/LighthouseIsle/game.json, scenery/LighthouseIsle/isle_interiors.vxw, scenery/LighthouseIsle/micro/isle_attic_key.vxw]
lastReviewed: 2026-11-29
---

# The cottage loft

The imported `isle_house.vxw` shell is one tall room: probing the center column
shows open air from y≈2.2 to the roof underside at y≈5.7, with no floor slab.
So “upper floor” is a **loft** added in `tools/isle_interiors.py` (the
source of truth for building furniture; re-running the script is deterministic).

## Construction

- Board floor at `fy + 2.05` (≈4.27 m): two voxel layers of wood over the
  interior rectangle, with a **1.1 m × 3.1 m stairwell** left open.
- Ten steps of 20 cm rise and 30 cm tread climb north through the opening —
  below the game player's step height, so the loft is genuinely walkable.
- The stairwell is structural: a sealed upper air pocket is flood-filled solid
  by `VoxelField`. Ground floor → open front door → outside air stays connected
  through the well.
- Bedroom under the higher north roof: bed with linen and pillow, a desk with
  a small brass key laid on it, and a mat-10 lamp so it is lit at night.

## Gameplay

`game.json` gained prop `attickey` (`micro/isle_attic_key.vxw`, pos
`[-13.55, 4.95, -7.35]`, scale 1) and a matching item “Loft key”. Props are
driven by `game.json`, **not** by a `world.json` layer; `vf_mcp write_object`
writes a WORLD layer at the scenery root, so the generated
`isle_attic_key.vxw` had to be moved into `micro/` and its manifest entry
removed. It is a standalone collectible: the generator-house key still spawns
by the driftwood, so the existing quest and its scripts are unchanged.

## Verification

- Interior layer grew from 105,106 to 110,423 voxels; bounds y[524..568].
- Exact voxel queries: slab solid at `x=379,y=555/556,z=452`; stairwell air at
  `x=392` in the same row; steps present down the column at `z=464`.
- The manifest was preserved through the re-bake (54 layers, 30 texture slots).

Cross-refs: [[concepts/lighthouse-isle]], [[concepts/sceneries]],
[[concepts/volcano-relief]], [[entities/hud-sidebar]].
