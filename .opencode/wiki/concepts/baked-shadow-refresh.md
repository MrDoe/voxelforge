---
title: Baked-shadow refresh — the clock fades it, a prop pickup re-derives it
tags: [shadows, splat, game, live-edit, sun, prop, surfel, measurement]
sourceRefs: [src/app/world/surfel_stream.cpp, src/app/game/game_mode.cpp, src/voxel/live_editor.cpp, src/voxel/live_editor.hpp, src/render/splat_pass.cpp, shaders/splat.frag, shaders/splat_tile_render.comp, tests/test_store.cpp]
lastReviewed: 2026-11-28
---

# Baked-shadow refresh

The splat backend bakes each surfel's sun shadow on the CPU at full-bake time
(`surfelize.cpp: shadowMarch` + `microShadow`). Two runtime events change the
inputs without triggering a full re-bake, and both used to leave visibly wrong
shadows:

1. **The day clock moves the sun** (`App::gameApplyClock` only sets `m_sunDir`).
   A full `rebuildSurfels()` costs ~2–3 s warm plus a ~190 MB upload, which is
   not acceptable every game minute.
2. **A prop is picked up.** `gameReloadMicro()` rebuilds the micro fields and
   their occluder list, but nothing re-runs the world surfels, so the prop's
   baked shadow stays painted on the ground.

## The clock: fade, don't fake it

`rebuildSurfels()` records the bake direction in `App::m_surfelBakeSun`.
`SplatUBO.uSplat3.z` carries a **shadow fade** (`SplatPass::setShadowFade`),
written per frame by the game clock:

```cpp
float day = glm::smoothstep(0.55f, 0.95f, glm::dot(sunNow, m_surfelBakeSun));
m_splatPass.setShadowFade(day);
```

`splat.frag` (and the tile path) decode the baked shadow and do
`shB = mix(1.0, shB, uSplat3.z)`. Full strength within ~18° of the bake
direction; gone by ~57°. **Editors are untouched**: the member defaults to
`1.0`, and every non-clock sun change re-bakes (`setSunAngles` →
`requestWorldReload`) and resets the dot product to 1. This is a deliberate
choice: a stale shadow pointing the wrong way reads worse than a soft one, and
it costs no hitch.

## A prop pickup: re-derive only the shadowed box

`gameUse()` captures the prop's world AABB **before** the micro reload
(`gamePropBounds`, matched by layer file and nearest the authored anchor). After
`gameReloadMicro()` it calls `gameRebakePropShadow`, which:

- projects the AABB **down-sun** by `height * (horiz / max(sun.y, 0.08)) + 1.5 m`
  — `sunDir` points toward the sun, so a shadowed surface lies down-sun of the
  occluder;
- converts the box to lattice cells and calls
  `LiveEditor::rebakeRegion(lo, hi, params)` (inclusive box);
- forces `params.sunDir = m_surfelBakeSun`, so the refreshed box matches its
  neighbours instead of the clock's current direction;
- patches each changed chunk with `SplatPass::patchChunkSurfels`.

`rebakeRegion` seeds a missing chunk first (GPU seed source or store fallback),
then calls `refreshRegion` with the half-open box it expects. The SVO reference
needs none of this: it marches shadows per fragment.

## Gates

- `tests/test_store.cpp: "chunk store: rebake region seeds and re-derives from
  the store"` — an unseeded chunk is seeded, and a store edit that bypassed
  `LiveEditor::stamp` is picked up by the region re-derive.
- The clock fade is exercised by game play; it is a no-op with the default
  `uSplat3.z = 1`, so every existing headless frame is unchanged.

Cross-refs: [[concepts/baked-sun-shadow-contract]],
[[concepts/dynamic-sun-shadows]], [[concepts/live-edit-surfel-parity]],
[[concepts/night-sea-mist]].
