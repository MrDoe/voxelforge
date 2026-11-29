---
title: Night sea mist — the post-tonemap fog must dim with the sun
tags: [fog, night, water, shader, atmosphere, lighthouse-isle, measurement]
sourceRefs: [shaders/volumetric_fog.comp, tests/fog_check.py, src/app/game/game_mode.cpp]
lastReviewed: 2026-11-28
---

# Night sea mist

`shaders/volumetric_fog.comp` (the `J` / `VF_VOLFOG` pass) composites
Rayleigh + Mie in-scatter over the post-tonemap image. It is deliberately
self-contained: no sky model, no heightfield, three bindings. Its **colour
constants are therefore its whole atmosphere model**, and they used to apply
unchanged at every time of day.

## The bug

With the sun 30° below the horizon, the pass still added
`kHazeCol = (0.70, 0.78, 0.90)` at `kAmbient = 1.0`, plus a forward-Mie lobe
`vec3(1.0,0.90,0.72) * hgPhase(cosT, 0.62) * 2.5`. Looking out over the sea,
that painted a bright blue-grey glow with a warm lobe toward a sun that was
not there.

Measured on LighthouseIsle, camera `(8,-0.2,-30) → (20,-1.0,-55)` at 640×360,
`--sun -30 96`:

| frame | mean luma | p99 |
|---|---:|---:|
| fog off | 15.73 | 43.35 |
| fog on (day constants) | 22.15 | 53.04 |
| fog on (fixed) | 15.42 | 43.27 |

The day-constant version lifted the scene **+41 %** and moved 52,589 pixels by
more than 10 luma codes. This is a *colour* bug, not a marching-distance one:
water writes a G-buffer hit (`splat.frag`, `hitType = 2`), so the pass already
marched to the water surface and never treated the sea as sky.

## The fix

Both terms now ramp with the sun's height:

```glsl
float day = smoothstep(-0.06, 0.28, sunDir.y);
vec3  hazeCol = mix(kNightHazeCol, kHazeCol, day);       // (0.035,0.050,0.085)
float ambient = mix(kNightAmbient, kAmbient, day);       // 0.10 .. 1.0
vec3  beta = hazeCol * ambient * mix(0.85, 1.15, phR)
           + vec3(1.0, 0.90, 0.72) * phM * kSunGlow * day;
```

At full daylight (`sunDir.y >= 0.28`) `day == 1`, so `mix` returns the old
constants exactly — every daytime frame and every existing `fog_check` view is
unchanged. After the fix the night sea shifts **−1.99 %** and only 43 pixels
(0.02 %) move by more than 10 codes.

A **day frame diff is a false alarm instrument here**: the two runs were
50 s apart and differed by 121 pixels in one corner — a soaring gull, whose
behaviour advances on the frame clock. Pin the behaviour (or disable micro
objects) before claiming a byte-identical day control.

## Gate

`tests/fog_check.py` gained `check_night_sea`: it renders the same sea view
with `--sun -30 96`, fog off/on, and requires the mean shift ≤ 8 % and the
share of pixels gaining >10 luma ≤ 2 %. The view is LighthouseIsle-specific,
so the case **skips itself** unless `VF_SCENERY` contains `LighthouseIsle`;
run it with:

```sh
VF_SCENERY=LighthouseIsle python3 tests/fog_check.py build/voxelforge
```

See [[concepts/volumetric-fog]] for the pass itself, and
[[concepts/sun-direction-pipeline]] for the one elevation→direction
conversion every sun control shares.
