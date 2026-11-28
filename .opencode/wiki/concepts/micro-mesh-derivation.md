---
title: Deriving a mesh from a micro voxel field (the non-destructive actor migration)
tags: [micro, mesh, export, marching-cubes, skinning, gate, isle, migration]
sourceRefs: [tools/micro_mesh_export.cpp, src/voxel/micro_mesh.cpp, tools/micro_mesh_check.cpp, scenery/LighthouseIsle/world.json, .opencode/wiki/concepts/geometry-format-policy.md]
lastReviewed: 2026-11-28
---

# Deriving a mesh from a micro voxel field

The geometry policy says an object whose parts move **relative** to each other
is a mesh actor ([[concepts/geometry-format-policy]]), because a traced field
poses its rest SDF through per-bone inverse transforms and that map is
discontinuous at every bone seam ([[concepts/micro-bone-claim-rule]],
[[concepts/micro-deformation-surface]]). The golf-course hazard: a procedurally
authored animal (the LighthouseIsle sheep/goats from `tools/isle_micro.py`)
has **no separate art** — its voxels are the art — so there is no `.stl` to
hand it.

**The route: derive the mesh from the layer's own SDF.** `vf_micro_mesh_export`
(`tools/micro_mesh_export.cpp`) reads a `.vxw`, builds its dense field with the
app's own `buildMicroField`, and extracts a closed STL. The `.vxw` is never
modified; it stays the rest-pose shading oracle and the rollback.

## The exporter's two measured decisions

1. **Marching cubes, table-free (face-pairing loops), NOT surface nets or
   marching tetrahedra.**
   - Marching tets with a fixed 6-tet split is **not conforming**: the
     shared-face diagonals disagree between neighbours, so the "closed" mesh
     carries T-junctions (measured: **66,800 open edges** on the sheep).
   - Surface nets is watertight but its averaged vertices **pinch 1-cell-thin
     features**: the goat's horns lost 286 field cells (98.42% agreement).
   - Table-free MC (each cube face pairs its crossings by a rule that reads
     only that face's four corner signs — shared by both neighbours) is closed
     across cubes by construction and puts vertices **exactly on the
     trilinear zero crossings**, so every lattice sample keeps its sign.
2. **Vertices live in the records' object frame** (cell centres at
   `(i + 0.5 − margin) · voxel`), Y-up. Do **not** pre-normalise:
   `loadMicroMesh` rebases the AABB min itself and records `restOffset`.

Output: `scenery/<name>/micro/<stem>_from_voxels.stl`, welded by quantised
position. The `from_voxels` token is load-bearing: `vf_micro_mesh_check` keys
its **99% derived** agreement bound off it (authored art keeps the 95% bound).

## The instrument bug this route exposed

`voxelizeMicroMesh` (the parity fill every mesh gate and the deformer use)
cast its +x ray with a ~1e-4 *relative* off-axis jitter — effectively
**co-planar** with the lattice planes `z = (iz+0.5)·voxel` and
`y = (iy+0.5)·voxel`. A mesh whose triangles lie on those planes (exact MC)
had a whole class of crossings decided by float noise: **96.25%** against the
very field it was extracted from. Surface nets' inward bias dodged the flaw
(100%), which masked it. Fix: offset the row ray **by a fraction of a cell**
(y +0.13, z +0.17 cells, i.e. `0.63`/`0.67` in the formula) — off-plane, still
inside the cell so the row bucketing stays valid. Result: all derived animal
meshes **100.00%**. Do not bias geometry to satisfy a broken instrument.

## Measured results (2026-11-28, LighthouseIsle)

| layer(s) | mesh | agreement | appearance | topology |
|---|---|---|---|---|
| isle_sheep_1/2/3 | one shared `isle_sheep_from_voxels.stl` (12,912 v / 25,820 t) | 100.00% ×3 | 0 missed | 0 open, 0 non-manifold |
| isle_goat_1 | `isle_goat_from_voxels.stl` | 100.00% | 0 missed | closed |
| isle_goat_2 | `isle_goat_2_from_voxels.stl` (geometry differs!) | 100.00% | 0 missed | closed |
| alpaca (authored art) | unchanged | 95.63% (bound 95) | 0 missed | closed |

The three sheep are **geometry-identical** (their `.vxw` differ only in
colour), so they share one mesh; the two goats **differ** — always gate each
instance against its own field.

## Manifest recipe (non-destructive)

Add to the existing layer entry, nothing else:

```json
"meshSource": "micro/isle_sheep_from_voxels.stl", "meshUp": "y"
```

Rules that cost sessions: the app **rewrites `world.json` from its startup
layer list on every run**, so edit with the app stopped and verify with
`git diff scenery/`; every parsed key must be in the writer (it is); the
top-level `textures` table is preserved verbatim. The loader repairs winding
at load (`orientMeshWinding`) and resolves per-vertex appearance from the
rest field — the shipped meshes report 100% resolved, 0 fallbacks.

## Status

- **Done:** sheep ×3, goats ×2 (grazers — the reported "back splits up and
  reappears" holes at the neck seam; before/after shots in
  `tests/screenshots/wip/`).
- **Next per the plan:** gulls (soar) and crabs (scuttle), then props with
  existing downloads (the seven-prop `vf_mesh2micro` flow,
  [[concepts/mesh-to-micro-authoring]]), then procedural uniques; the traced
  overlay retires last, only after posed-mesh picking lands.
