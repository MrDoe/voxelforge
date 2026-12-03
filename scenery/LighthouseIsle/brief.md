# LighthouseIsle — direction brief

Declared before building, per the world-taste process. One direction per key;
the day clock (Castaway: 17:00 → night) is the spine, and each hour below is
its own direction, never a blend.

```
WORLD:      a tropical island at evening: lighthouse headland, jetty and wild
            north shore, barn/house and windmill inland, the sailing ship off
            the east coast
TIME:       one evening arc on the game clock (17:00 golden → 20:00 night)
HERO SHOT:  the lit lighthouse with the village and windmill behind it, dusk,
            seen from the sea to the north-east            (check camera "hero")
DIRECTION:  four keys, table below (family + numbers from the skill's
            references/art-directions.md, adapted to the isle)
CAMERA:     ground level for hero/ground/away/motion, sea level for wide
DIALS:      REALISM 7  ·  DENSITY 7  ·  LIFE 8
```

| key | clock (arc) | sun elev/azim | direction family | signature | kills it |
|---|---|---|---|---|---|
| golden | 17:00 | +15.5° / 255° | #6 tropical island, lowered sun | clear shallow water, warm sand, long shadows | water one flat colour; palms as cones |
| sunset | 17:50 | +2.6° / 268° | #1 golden-hour coast | a path of sun glint on the water | water as bright as the sky |
| dusk | 18:25 | −6.5° / 281° | #18 blue hour, coastal | deep-blue sky that still holds colour; the lighthouse and campfire are the only warm lights | black sky; several competing warm lights |
| night | 20:00 | −30° / 300° | #5 night street, islandised | moonlit silhouettes, one warm lighthouse beam | pure black with no sky tint; a bright "fixed" night |

Measured anchors this brief inherits from the engine (do not re-derive):
the day reference 34°/238° is the frame every regression gate is calibrated to;
the night preset is −30°/96° (not the clock's 20:00, which is −30°/300°).

## How the hours are reached

- Editor / headless: `VF_TEST_SUN_TIME="HH:MM"` (analytic arc in
  `src/app/ui/sun_time.hpp`: 06:00 east, 12:00 +60°, 18:00 west, 00:00 −60°).
- Game: `clock` in `scenery/LighthouseIsle/game.json` (start 17:00,
  `secondsPerMinute`); `App::gameApplyClock` moves the sun, the shader derives
  sky, moon, stars and lamp warmth from it.
- Shadows are CPU-baked per surfel at load time, so the game's clock moves the
  light but not the baked shadows (documented rough edge in docs/game.md).

## Check

```
python3 tools/scene_check.py --scenery LighthouseIsle
```

Renders `scenery/LighthouseIsle/check.json` (5 cameras × 4 hours), writes a
contact sheet per hour with `refs/<camera>-<hour>/` beside each render, a cycle
sheet, and `report.md` with numbers. References were collected with the
world-taste `refs.mjs` (CC-only, credits in `refs/CREDITS.md`, misses in
`refs/REJECTED.txt`).
