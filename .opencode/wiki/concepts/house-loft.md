---
title: LighthouseIsle cottage loft — a walk-up upper floor with a bedroom and key
tags: [lighthouse-isle, interiors, gameplay, voxel-authoring, loft]
sourceRefs: [tools/isle_interiors.py, scenery/LighthouseIsle/game.json, scenery/LighthouseIsle/isle_interiors.vxw, scenery/LighthouseIsle/micro/isle_attic_key.vxw]
lastReviewed: 2026-11-29
---

> ### REVERTED 2026-11-29
> The loft/stair attempt was rolled back. The imported cottage is only ~5.7 m
> of clear interior height and its walls are rotated 18° inside an AABB, so any
> axis-aligned floor either protruded through the gable as a wooden deck or
> left <1.5 m of headroom at the stair opening. It also blocked the scripted
> route into the house and failed `game_check`. `tools/isle_interiors.py` and
> `isle_interiors.vxw` are back at `origin/master`; the attic key prop/item
> were removed. A real upper floor requires raising/rebuilding the roof (a
> mesh re-import plus a new gable), not another floor slab. The notes below
> are kept as the design record of what failed.

# The cottage loft (design record — not shipped)

The imported `isle_house.vxw` shell is one tall room: probing the center column
shows open air from y≈2.2 to the roof underside at y≈5.7, with no floor slab.
So “upper floor” is a **loft** added in `tools/isle_interiors.py` (the
source of truth for building furniture; re-running the script is deterministic).

## Construction

- Board floor at `fy + 1.68` (≈3.90 m): two voxel layers of wood over the
  interior rectangle, with a **1.1 m × 2.7 m stairwell** left open.
- A **solid wooden staircase** runs north from just inside the door at
  `x = cx - 0.2` (world ≈ −12.2), z ≈ −8.4 → −6.0: ten 17 cm rises with 26 cm
  treads, riser boards and filled stringers under each tread, continuous side
  stringers, a waist-height handrail and newel posts at both ends. The first
  flight sat at the north hearth and was swallowed by the chimney breast —
  that is why it moved to the clear central run; the ground-floor table moved
  east of it. The player's step height is 0.45 m, so the stairs are walkable.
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
