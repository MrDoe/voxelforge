---
title: Smooth brush — mean-normal plane flatten (terrain + object surfaces)
tags: [live-edit, terrain, object, chunk-store, smoothing, brush, surfels, plane, undo, water]
sourceRefs: [src/voxel/chunk_store.cpp, src/voxel/chunk_store.hpp, src/app/edit/live_edit.cpp, src/app/app.hpp, src/voxel/live_editor.cpp, tests/test_store.cpp, tests/live_edit_check.py, docs/rendering.md, AGENTS.md]
lastReviewed: 2026-11-24
---

# Smooth brush — mean-normal plane flatten

**Smooth** (`ChunkStore::makeSmoothEdits`) no longer relaxes each cell toward a
*local* average. It flattens the whole selection toward **one plane**, and it
does so as a **surface-position** edit (never a per-voxel occupancy filter).
The plan is computed before the first `ChunkStore::apply`, so every row sees
the same pre-stroke snapshot.

## The plane fit (2026-11-24)

- **Orientation** = the area-weighted **mean normal** over all selected
  surface samples.
- **Anchor** = the surface centroid, and the fit includes a read-only
  **surrounding ring** (the brush footprint plus ~1 m of surface beyond it).
  That ring is what makes a patch on a slope flatten to *that slope's* plane
  instead of cutting a horizontal shelf, and what makes a short grounded bump
  collapse onto the floor around it — no special-case ground substitution is
  needed for the target any more.
- **Precision path**: `App::collectSmoothPlane` reads the surfels actually
  rendered around the pick — cached `LiveEditor` runs where present, otherwise
  `SplatPass::readChunkSurfels` (the same readback a first-touch stamp seed
  pays). Surfels carry continuous positions and the bake's smoothed normals
  (terrain tops include the heightfield-gradient blend), so the fit is more
  precise than quantised voxel occupancy. Water and synthetic edge bridges
  never vote; cross-ownership votes are down-weighted (ground 0.5 for an
  object bump, object surfels 0.3 for a terrain pick so terrain still wins).
  A fit needs at least one vote **within 0.5 m** of the pick: a stale/buried
  headless cell has no local surface and falls back to the store fit rather
  than adopting a plane metres above it.
- **Voxel fallback** (unit tests, no GPU surfels): terrain tops vote with a
  separable-Gaussian distance weight and a mean height-gradient normal; object
  rows vote with the picked face's one-sided axis as the normal. The same
  footprint-plus-ring rule applies.

## Per-cell motion

For a surface point `p`, signed distance `d = dot(p − plane.point,
plane.normal)`; the target is `current + lround(−d / (VOXEL · n_axis) ·
strength · falloff)`, capped at **±4 cells per stamp** (`kSmoothStepCapCells`).
`n_axis` is `n.y` for terrain columns or the row axis for object surfaces,
floored at 0.25 so a near-perpendicular plane cannot turn one stamp into a
cliff. Fixed point = the plane, so repeated stamps converge (a wide brush's
rim moves only a fraction of a cell per stamp, so it takes a few stamps).

- **Terrain pick**: Clear for a lower top, terrain-owned Set for a higher one.
  Object-owned columns are never sampled as terrain; a span containing an
  object is skipped. The old `kSmoothMinCoverage` (0.6) window guard still
  protects voids/building edges — the Gaussian kernel is now used only for
  that coverage gate, not to compute the target.
- **Object pick**: the row axis is the picked cell's **one-sided** face (solid
  on one side, air on the other; the SDF gradient breaks a thin wall's tie,
  and a diagonal rod is left alone). Each row is projected onto the plane
  along that axis and moved as one contiguous Clear/Set span, so a bump is
  removed whole (no floater) and a notch fills. A row with no lateral neighbour
  on its own face (a 1-cell post) is kept. Fills are always object-owned, so
  the height texture and water bed never change.
- **Preserve volume** softens the step as a *fraction of the step taken*
  (`kSmoothTaubinReinflate` 0.53). A constant re-inflation offset went negative
  at the brush rim and inverted a cut into a moat — measured and rejected.

## Invariants that survived the rework

- One contiguous span per row/column; no per-voxel occupancy filtering (a 3-D
  majority pass killed mutually-supporting cells and floated the survivor).
- The exact refresh margin: object-surface batches flag `objectSurface` so
  `App::applyEditLive` uses `LiveEditor::kExactStampMargin` (12 = the store's
  SDF band) instead of ±3; undo/overlay restore use the exact margin too.
- Undo, overlay and height-texture patching are brush-agnostic; no schema change.
- The blue hover marker stays a conservative ball: the gate
  `live_edit_check.py check_preview(blue=True)` pins its colour, and the tint
  can only mark existing geometry anyway.

## Diagnostics

`VF_SMOOTH_PLANE=1` logs the fit (normal, point, surfel counts/rejections,
weight) and shows `surfel` vs `voxel` source. `VF_TRACE=1` adds the plane to
the `smooth terrain:` / `smooth object:` batch lines (those prefixes are
asserted by the live-edit gate). `VF_SMOOTH_PROBE=1` prints the fit plus every
column's plane crossing (`dev`) and planned target. The footer readout
(`N columns, D widest run, +R up`) makes a sub-voxel relaxation legible.

## Tests

`tests/test_store.cpp` keeps the nine original smooth cases (wide ridge,
sigma cap, void window, spike + object protection, object bump, wall/post/
staircase fixed points, notch fill, pit raise, live top beyond the search
band) and adds three hint cases: a tilted plane hint flattens a quantised ramp
to its own slope (a horizontal hint cuts it down), a surrounding plane
collapses a grounded bump and converges, and an invalid hint falls back to the
voxel plane. `tests/live_edit_check.py` (full gate) still drives an
object-pick Smooth from the hero camera and asserts the object log branch.

See [[entities/live-edit-brush]] for the brush workflow,
[[concepts/brush-preview-visibility]] for the hover tint, and
[[concepts/water-plane]] for the fixed-level water interaction.
