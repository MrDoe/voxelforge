---
title: Surfel LOD — flatness-gated thinning with gap-free enlargement
tags: [surfels, lod, splat, performance, surfelize]
sourceRefs: [src/voxel/surfelize.cpp, src/voxel/surfelize.hpp, src/render/splat_pass.cpp, src/app/world/surfel_stream.cpp, AGENTS.md]
lastReviewed: 2026-12-09
---

# Surfel LOD: thin distant flat surfels, enlarge gap-free (design, 2026-12-09)

**Status: implemented 2026-12-09 (phases 1–3), lod3 ADOPTED** (overview A/B
with/without lod3: mean abs diff 0.035/255, 0.09 % of pixels >12 — visually
indistinguishable, per the user's adoption rule). Written for the request
"surfels that are far away and form a flat plane are thinned and enlarged so
there are no gaps". Decisions taken with the user the same day: (1) large
flat OBJECTS stay out of the merge gate — they belong in mesh actors (more
efficient, and the engine's destruction/live-edit of them is not required),
so the gate remains terrain-only; (2) screen-space selection is primary, the
metre thresholds remain as outer caps (`VF_LOD_PX=0` restores pure metres);
(3) lod3 (8×) adopted on the A/B above. Measured at the meadow camera
(640×400, sheep frozen): geo 8.3–9.1 ms with the new selection vs 9.0–9.1 ms
legacy metre thresholds — near views gain little (rings barely engage and
gate fallbacks keep members), far views cut instances 4×/16×/64×; the
extent experiment (1.02 → 0.85) measured only −7 % geo with a visible rim
change (1.1 % of pixels >12 frozen A/B) and was NOT adopted.

## What exists today (shipped)

- **Bake-time block merges, terrain only** (`buildSurfels`, `surfelize.cpp`):
  per 16³ chunk, lod1 = 2×2×2 cell blocks, lod2 = 4×4×4. Each block emits one
  disk at the centroid with mean normal/bent/shadow/AO and radius
  `r = min(0.5, max(coverBase, spread + meanR))` — `spread` is half the member
  bbox diagonal, `coverBase` 0.20 m (lod1) / 0.30 m (lod2). Majority material,
  plus a minority disk when ≥25 % and ≥2 cells (`lodMaterialSplit`:
  shorelines/snowlines). Objects and hard-edge bridges ride along **unmerged**
  (trees must never vanish). Isotropic (`tan_aspect.xyz = 0`).
- **Draw-time selection per chunk** (`SplatPass::computeDraws`): nearest point
  of the chunk AABB vs fixed metres — `VF_LOD1` 20 m, `VF_LOD2` 60 m
  (`VF_LOD=0` disables). Whole chunk swaps to the ring run; empty ring falls
  back to base. Layout `[base|edge|micro]` per chunk in the paged buffer, then
  contiguous `lod1Range`/`lod2Range`/`water` tails. Live-edit patches drop the
  LOD ring until the next full reload (`m_lodValid`).
- **Micro-detail tail** is distance-culled separately (`microStart`), kept
  farther out on object chunks (`objectChunks`).

## Gaps in the current scheme (what this design closes)

1. **No flatness gate** — every terrain block merges, cliffs and creases
   included; the mean normal smears them. The request's condition ("form a
   flat plane") is not tested anywhere.
2. **The 0.5 m radius cap breaks the coverage invariant** for larger blocks:
   a flat 8×8 plane block needs `spread + meanR ≈ 0.57 + 0.14 = 0.71 m`; the
   cap would under-cover and open silhouette gaps. It is harmless only
   because 4×4 blocks stay under it.
3. **Metre thresholds are resolution-blind** — 20 m at 540p and at 4K are
   very different pixel footprints; the same ring serves both.
4. **Hard per-chunk swap** at a fixed distance pops (whole 6.4 m chunk changes
   density in one frame, visible as a crawling boundary while moving).

## The invariant: gap-free enlargement

Base level: spacing `s0 = VOXEL`, radius `r0 = 1.4·VOXEL`, normalised Gaussian
(`alpha = op·exp(−0.5·(d/(σ·r))²)`, σ = `VF_SPLAT_SIGMA`). Coverage is
**scale-free**: if a merged level keeps `r / s = 1.4` (s = merged-centre
spacing), the normalised overlap geometry — hence accumulated alpha per unit
area — is identical at every level. Two violations must be corrected:

- **Centroid jitter**: merged centres sit at member centroids, off the regular
  lattice by up to `s/2`; worst-case neighbour spacing grows. The shipped
  `spread + meanR` is the right shape (covering radius of the member set plus
  a member disk) — keep it, but as a **floor, not a capped value**:
  `r = max(spread + meanR, 1.4·s·0.72, meanR)` with **no upper cap**
  (the 0.72 ≈ 1/√2 factor accounts for the Voronoi vertex being at `s/√2`;
  tune against the coverage audit below). Formally: every member centre must
  lie within `r − r_member` of the merged centre, and every point of the
  block's plane patch within `r` of some merged centre — the first is
  `spread + meanR`, the second follows from the regular block grid plus the
  floor.
- **Sheet collapse**: a block containing two parallel sheets (roof + floor)
  passes a naive plane fit and would merge them into one phantom disk. The
  gate below tests thickness along the fit normal.

Note the renderer already seals pinholes twice (depth-prepass base draw writes
the nearest disk opaque), so "gap" here means **band-pass coverage and
silhouette**: sky bleed is impossible, but a thinned band at a block border
reads as a soft seam. The invariant above keeps band alpha at base level.

## Block merge with flatness gate (bake time)

Per chunk, per level (2×, 4×, later 8×), per material group (existing
split): accept the merge iff **all** hold for the group's members:

- **Planarity**: least-squares/PCA plane through member centres (or the
  cheaper Newell normal from the block grid); `max_j |dist(c_j, plane)| ≤ ε`
  with `ε = max(0.35·VOXEL, 0.12·s)`.
- **Thickness**: spread of centres along the fit normal `≤ max(ε, 1.0·VOXEL)`
  — one sheet only (kills roof+floor and double walls).
- **Normals**: `max_j angle(n_j, n̄) ≤ δ` (start δ = 12°) and resultant
  `|Σn_j|/N ≥ cos δ`.
- **Material**: as today — majority disk; minority disk only if it passes the
  same gate on its own members (today it merges unconditionally).

On failure the block is emitted **unmerged at this level** (its finer members
ride inside the ring run; the ring is then a mixed-resolution run, still one
draw). Objects, foliage, water, bridges, exact-face squares and micro
children never enter the gate (existing exclusions). Merged shading: centroid,
mean normal/bent/AO as today; baked shadow stays the mean (gate ⇒ one sheet,
edges are sub-pixel at the distances where the ring is used — revisit with
`min` only if the A/B shows shadow leaks).

## Selection: screen-space, with hysteresis

Replace the metre thresholds as the primary criterion (metres remain as an
outer sanity cap): per chunk, from the existing nearest-AABB-point distance
`d` and the ring's stored max radius `r_k` (new per-chunk bake metadata, one
float per ring):

```
px_k = r_k · (viewportH/2) / (d · tanHalfFov)     // projected disk radius, px
choose coarsest k with px_k ≥ τ   (τ ≈ 2 px, VF_LOD_PX; 0 = legacy metres)
```

Per-chunk ring state with a hysteresis band (up-switch at `τ`, down-switch at
`1.3·τ`) kills boundary flicker without crossfade infrastructure; the
scale-free coverage makes the switch itself near-invisible. Selection stays
per chunk on CPU (`computeDraws` already evaluates 4096 distances/frame) — no
per-surfel work, no buffer-layout change.

## Phasing

1. **Flat gate on lod1/lod2 + uncapped radius** (`SurfelParams::lodFlat`,
   hatch `VF_LOD_FLAT=0` = today's bit-exact rings). No layout change.
2. **Screen-space selection + hysteresis** (`VF_LOD_PX`, default τ = 2;
   `VF_LOD_PX=0` = legacy metres).
3. **lod3 = 8×8×8** only if phase 1–2 measurements say the far field still
   dominates instance counts (needs the uncapped radius from phase 1).

## Verification plan

- Unit (`test_surfelize`): flat 4×4 plane → one disk, `r ≥ spread + meanR`,
  no cap; stepped block → unmerged members; two-sheet block → unmerged.
- Coverage audit (existing TRACE audit over the final set incl. rings):
  unsupported-disk count must not exceed the `VF_LOD=0` baseline.
- Pixel A/B at fixed cameras (overview = worst case): L2 vs base, sky-bleed
  pixels = 0, plus instance counts and frame ms vs the metre thresholds.
- Live-edit parity untouched: rings remain full-bake only.

## Decisions (2026-12-09)

1. **Terrain only.** Large flat objects are mesh-authoring territory
   (`meshSource`/glTF actors), not merged surfels — more efficient there,
   and live-edit destruction of them is not a requirement.
2. **Screen-space primary, metres as caps.** The pixel threshold tracks
   resolution and zoom; the metre caps (`VF_LOD1`/`VF_LOD2`, lod3 at
   `2×VF_LOD2`) bound how coarse a ring may appear. `VF_LOD_PX=0` = legacy.
3. **lod3 measured, then decided** — adopted only if visually indistinguishable
   in the A/B below.

## Implementation notes (as built)

- Gate (`SurfelParams::lodFlat`, `VF_LOD_FLAT=0` = legacy bit-exact): per
  material group, resultant `|Σn|/N ≥ 0.985` and RMS deviation along the mean
  normal from the accumulated covariance `Σpp` within
  `min(0.5·eps, 2·eps/√N)`, `eps = max(0.5·VOXEL, 0.12·s)`. Failed groups emit
  their members unmerged inside the ring (one re-scan of the chunk, only when
  something failed). Radius: `max(spread+meanR, 1.4·s·0.72, meanR)`, no cap.
  `ppSum` is accumulated unconditionally (cheap; the gate needs it).
- lod3 (`SurfelParams::lodRing3`, app-gated on `lodFlat`, `VF_LOD3=0` off):
  appended after lod2 like the other rings; `SplatPass` shifts/invalidates it
  with the same paths as lod1/lod2 (`growOpaque`, `patchChunkSurfels`).
- Selection (`VF_LOD_PX`, default 4): spacing-based —
  `px_k = s_k·(H/2)/(d·tan)`, `s_k = VOXEL·2^k`; finest ring with `px ≥ τ`,
  else coarsest valid; metre caps still gate (`lod1 ≥ VF_LOD1`,
  `lod2/lod3 ≥ VF_LOD2`); hysteresis ×1.3 both ways via `m_lodRingState`
  (reset on upload/patch). Viewport height arrives via `record()` →
  `m_frameHeightPx`. (An earlier radius-based version was dropped before
  use: lod2 disks stay multi-pixel across the whole 102 m world, so lod3
  would never have engaged — spacing is the scale that actually vanishes.)
- Pinned by `tests/test_surfelize.cpp` ("flat plateaus merge with uncapped
  radii, steps do not merge"): flat plateau lod3 radius > 0.55 m (legacy
  ≤ 0.5 cap), stepped plateau gated lod2 count > legacy and fallback members
  keep base radii where legacy disks are all ≥ 0.30 m.
