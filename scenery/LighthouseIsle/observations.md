# LighthouseIsle — observations from the references

Written 2026-12-02 from the first scene-check runs. Numbers are means on a
320x180 downsample: luma (0-255), contrast (std), HSV saturation, share of
pixels with luma < 30, share of green-dominant pixels. References collected
with the world-taste `refs.mjs` (CC-only; see `refs/CREDITS.md`, near misses in
`refs/REJECTED.txt`).

## Reference targets (2 photos per set)

| set | luma | contrast | sat | near-black % |
|---|---|---|---|---|
| hero-dusk | 118 | 49 | 0.16 | 2.7 |
| hero-night | 99 | 43 | 0.42 | 7.0 |
| wide-golden | 115 | 49 | 0.18 | 5.7 |
| wide-dusk | 71 | 51 | 0.47 | 29.6 |
| ground-golden | 146 | 61 | 0.13 | 2.7 |
| away-sunset | 102 | 52 | 0.67 | 20.8 |
| motion-dusk | 135 | 62 | 0.29 | 11.6 |

Caveats that stop these becoming false targets: the hero-dusk photos are grey
overcast Scottish/Sopot lighthouses (our dusk is bluer), hero-night photos are
long exposures with beams (luma 99 is not a night-landscape target), and the
dusk references range widely (71 island silhouette .. 135 painting-like
sunset). Compare shape and colour, not the absolute luma.

## What the first run caught

The four-hour run (golden 17:00, sunset 17:50, dusk 18:25, night 20:00) found
the day/night transition broken at dusk:

| dusk camera | before (18:25) | wide-dusk ref |
|---|---|---|
| hero | luma 21.0, 72.9% near-black | 117.8 |
| wide | luma 27.9, 56.1% near-black | 70.6 |
| ground | luma 13.9, 78.3% near-black | - |
| away | luma 13.8, 77.3% near-black | - |
| motion | luma 15.3, 74.1% near-black | 134.9 |

Root cause: `nightFactor()` in `shaders/common_base.glsl` reached **0.95 at
sun -6.5 deg** (full night at -8 deg), so dusk collapsed into night before a
blue hour existed. Fixed by widening the night edge to -17.5 deg (y = -0.30,
the end of nautical twilight). Both pinned presets stay bit-identical because
smoothstep clamps (day 34 deg above 0.06, night -30 deg below both windows);
`night_check` passed after the change.

After the fix, same run:

| dusk camera | luma | near-black % | notes |
|---|---|---|---|
| hero | 57.2 | 44.1 | lantern lit, sky holds colour; no ship (see below) |
| wide | 68.8 | 23.0 | **matches the 70.6 reference** |
| ground | 38.2 | 66.3 | silhouetted palms, reads as blue hour |
| away | 34.8 | 62.2 | |
| motion | 38.9 | 59.8 | aimed at land, not the ship (camera needs work) |

## Named differences still open (biggest first)

1. **The ship is not in the world.** `isle_sailing.vxw` is `"enabled": false`
   in `world.json` (placing offset `pos: [5.0, -0.5, -31.3]`), so no camera can
   frame it. The brief's hero and Castaway's "ship is leaving" want it back;
   re-enabling the layer is a scenery decision for the owner of that work.
2. **Night is near-black:** luma 9.6-21.3, 84-98% of the frame below luma 30.
   Deliberate: `kMoonCol` 0.10 and the night gate pin a dark night; the
   references are long exposures. Decide the mood, then check only that
   shadows carry sky blue and the lighthouse is the one warm light. Do not
   chase reference luma here.
3. **Golden wide reads bright and washed:** 139 vs ref 115, sat 0.13 vs 0.18.
   The haze/fog lifts it; check the sun-away golden view before touching fog.
4. **Golden ground is darker than the sunny driftwood refs:** 100 vs 146 - the
   camera looks into the low sun, the refs are front-lit. Re-shoot or accept;
   do not dim the refs' role.
5. **Three greens / shadow tint:** not measured by the tool. Eyeball the
   ground and hero sheets at 17:00 (refs: yellow-green tips, dark roots,
   blue-purple shade).

## Gate status with the change

- `night_check.py`: PASSED (ratios 0.071 / 0.075 / 0.084; windows unchanged at
  the pinned presets).
- `visual_check.py`: fails only on the layer-ownership colour probe plus a
  device-lost hiccup - it reads the manifest, which this working tree has
  already modified; not related to the shader change.
- `fog_check.py`: fails on `sun-lobe` volumetric forward scatter; a different
  subsystem, also pre-existing in this tree.

## Next actions

1. Decide the ship layer (owner of the isle work), then frame the hero on it.
2. Two-round polish: hero composition, then golden haze - one change per run,
   compare with `tools/scene_check.py --scenery LighthouseIsle`.
3. If blue hour still reads short of the 71-luma reference after that, add a
   per-hour `look` track (exposure) rather than re-tuning the global curve.
