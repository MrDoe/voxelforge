---
title: Sea water — shared animated wave field, surf and horizon
tags: [water, sea, shader, animation, beach, lighthouse-isle, horizon]
sourceRefs: [shaders/common_base.glsl, shaders/common_splat.glsl, shaders/svo_raymarch.comp, tools/isle_gen.cpp]
lastReviewed: 2026-11-29
---

# Sea water and the wider beach

The water is still ONE fixed-level analytic plane at `WATER_LEVEL = -0.9`;
the world-wide 0.2 m surfel grid is coverage only. Nothing here reintroduces
per-column water or flood propagation
(see [[concepts/water-plane]]).

## Waves

`waterRippleN(p)` now lives in `common_base.glsl`, so splat, SVO and the tile
OIT path **cannot drift into different wave fields**. It sums four travelling
directional waves (0.9–2.3 rad/s) plus a fine chop layer, taking its phase
from `pc.misc.y` (clock seconds). It replaces the old two-sine ripple that was
duplicated inline in `svo_raymarch.comp`.

Measured on LighthouseIsle (960×540, hero beach camera, `--animtime 0` vs `3`):

| | mean abs diff | pixels >10 |
|---|---:|---:|
| old ripple | 5.77 | 17.13 % |
| wave field | **7.39** | **27.30 %** |

## Photoreal-ish touches

- **Surf line surges** with the same wave phase (`smoothstep` width 0.42 ±
  0.09·sin), instead of a static noise stripe.
- **Shallow subsurface scattering**: looking toward the sun through shallow
  water adds a turquoise in-scatter that decays at 1.6/m.
- Reflections, absorption, bed caustics, foam and fog remain unchanged in
  shape; both backends use the same expressions.

## Horizon

`openSea()` previously melted the analytic sea into the sky over 0.012 rad
(~0.7°), which is narrow enough to alias into a hard line. The blend is now
0.035 rad (~2°), with the same `1-exp(-t·0.0016)` extinction the in-world
water uses, and ripples fade with ray distance as well as world-edge distance
(`gSeaCalm = max(edgeCalm, distanceCalm)`) to prevent horizon moire.
Verified on a true open-sea camera outside the island: row-to-row luma steps
≤1.34/255, no hard seam; a vision read calls it “hazy … blends into the sea
through haze with no hard seam”. A 0.055 mean before/after pixel difference
shows this view was already smooth — the change is insurance, not a visible
fix on that camera.

## Beach

`tools/isle_gen.cpp`: the shallow sand shelf now reaches to `d=1.46` (was
1.30), the dry ramp starts at `d=1.24` (was 1.16) and the jungle hills start
at `d=0.66` (was 0.74); the dune band is wider. `isleMat` widens the swash mat
to `wd > -0.90` (was -0.62). Anchors were re-probed after the bake: the ship
bed is -1.67 m (still afloat), jetty and backpack sit on +0.3 m dry sand.

Cross-refs: [[concepts/water-plane]], [[concepts/lighthouse-isle]],
[[concepts/volcano-relief]].
