# Castaway, round 2

Requests after the first playable version, in the user's words, with status.
Work happens on `feature/castaway-game`; nothing is committed unless asked.
Every scenery change is scoped to `scenery/LighthouseIsle`.

| # | Request | Status |
|---|---------|--------|
| 1 | "We need more animals. Also add flying seagulls." | done: 3 sheep, 2 goats, 3 crabs, 5 gulls (flapping, with calls); object tracing made cheap enough for them |
| 2 | "the ship needs to be away from the coast far out on the sea" | done: moved south-east, lowered into the water, sails joined to the masts |
| 3 | "The lighthouse needs real stairs with the lamp in the upper part" | done: new tower with spiral stair and lantern room, climbed in the scripted quest |
| 4 | "all microvoxel objects are too small, can you increase their size by 100%" | done: per-layer and per-prop scale 2 |
| 5 | "Static lamps like the one on the lamp post is not shining." | done: lantern on the post, glowing lamp glass, lights from micro objects, night reflection fix |
| 6 | "we need to start the game in the evening, and time changes faster than in real life" | done: 17:00, one game minute per 3 s, holds at 20:00 |
| 7 | "remove the bedroom at the volcano." | done: 12 layers disabled; stray boxes near it removed |
| 8 | "remove the floating sign near the ship and the floating surfels near the ship over sea" | done |
| 9 | "fix the windmill's shape and integrate it into the game's mission. It can be repaired. When repaired, it should rotate." | done: new tower and wheel, cog quest, spins when repaired |
| 10 | "Also search for other things that are incosistent and need to be corrected." | done, see findings |
| 11 | "We also need rendering options in the main menu" | done: main menu with options and quality presets |
| 12 | "and a fullscreen mode" | done in code (F11, menu); not seen on a real screen |
| 13 | "start in fullscreen by default" | done for interactive game runs |
| 14 | "the sea needs to extend indefinitely into the horizon (only visibly, not by voxels/sufels)" | done: both renderers |
| 15 | (relayed by another session) "The windwill should deliver power and will turn on all lights when repaired. Before, all lamps are off." | done; the great lamp still also needs petrol, hand torch unaffected - both to be confirmed |

Handled by another session at the user's request: daytime lamp wash (`lamps.day`),
backpack remodel (`micro/isle_backpack.vxw`).

## Audit findings (request 10) and what was done

- Sails not attached to the masts: spars added.
- Palm crowns and fronds hanging free: generator fixed, layer rebuilt.
- Lighthouse-barn path floating over low ground: draped onto the terrain.
- Stray `ai_edits`: a frame over the sea, a stick in the air, boxes and buried
  pieces at the volcano: removed.
- A reef rock hovering above the seabed: stands on it now.
- Lighthouse doorstep stones 28 m off, sealed stair top, encased lantern glass:
  fixed by the new tower.
- A stool without a leg, a pot beside its shelf, the jetty lamp one cell above
  its post: supports added.
- Micro lamps and vases half buried: seated on the ground.
- A boulder and a tree blocking the windmill: removed.
- Props snow white, grey or glowing (compass, radio, torch, petrol can):
  repainted from their meshes.
- Sea ending at the world edge; mirror-like ground at night: fixed.
- Authored manifest `lights` are ignored by the engine (left as is).

## Test status (2026-11-28)

Passing: unit, app, world, store, fog, game, night, mcp, and `texture_check`
when run with `/usr/bin/python3` (CTest's Python has no Pillow, so the
`textures` group and `fast_texture_check` cannot run through it).

Failing as on the starting commit `4bd60b2`: `visual_check` and
`fast_visual_check` (layer ownership), `micro_check` (vase shadow),
`fur_check` (two), `preview_check`, `live_edit_check` (four lines).

**New failure, from this work: `reflection_check` (splat, "open emissive
reflection is not visible"). Left as it is, awaiting a decision.**

- `ssr.comp` now dims the sky it reflects at dusk and night (the cause of the
  mirror-like ground). The check renders at night.
- The check's `project()` is turned 180 degrees (`right` is the negative of the
  `cross(fwd, worldUp)` its comment names), so its "floor" mask lies on the
  hillside above the panel. Before, it passed on the daytime sky reflected
  there; changed pixels inside the mask went from 264 to 38.
- Sampled pixels of the panel's reflection on the floor are identical before and
  after.
- With the sign corrected, the visibility test passes on both builds, but the
  wall-leak guard (`wall_frac > 1.0`) fails on both: 7.8 % before, 1.5 % now
  (splat). A repair needs that threshold or region re-decided.
