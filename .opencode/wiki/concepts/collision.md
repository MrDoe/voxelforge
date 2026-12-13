---
title: Collision — the free-fly editor camera, the game player and the walking alpaca
tags: [collision, camera, micro, walker, chunk-store, testing]
sourceRefs: [src/voxel/collision.hpp, src/voxel/collision.cpp, src/app/world/collision.cpp, src/app/frame/run_input.cpp, src/app/frame/run_startup.cpp, src/app/app.hpp, src/app/world/micro_objects.cpp, src/voxel/micro_field.hpp, tests/test_collision.cpp, AGENTS.md]
lastReviewed: 2026-12-09
---

# Collision — the free-fly editor camera, the game player and the walking alpaca

Three consumers, **one oracle**: the game player's body is a box/cylinder, a
walking micro object (the alpaca) is a short vertical cylinder, and the world
editor's fly camera is a 0.25 m sphere — but that last one is **OPT-IN**
(`VF_NO_COLLIDE=0`). The editor flies free by default because a world editor
has to reach sealed interiors, and a closed door must not lock the user out.
All shapes ask a caller-supplied `bool solid(worldPoint)` and the sweep itself
is pure geometry (`src/voxel/collision.{hpp,cpp}`), which is why the same unit
tests pin the camera and the animal against an analytic wall. The live wiring
is `src/app/world/collision.cpp`; the game player's `Player::step` is separate
and always collides.

## The oracle is the LIVE store, not the load-time field

- **World** — `App::worldSolidAt` reads `LayeredWorld::store().cellAt(...)`
  (the live `ChunkStore`), not `VoxelField`. An edit is collidable the moment
  it lands: a carved tunnel becomes walkable, an added wall blocks. The store
  already carries terrain + objects + runtime edits, so there is no second
  geometry path to keep in sync.
- **Micro** — each object is its own fine lattice, sampled in its **baked
  frame** after undoing every transform the renderer applies. The order is
  load-bearing and mirrors the shader ([[micro-voxel-svo-overlay]]):
  1. undo the staged **Move** offset (`q -= m_moveDelta`),
  2. undo the **behaviour** (`MicroBehaviour::toLocal`) unless a stage holds it,
  3. undo the staged **rotation** about the canonical pivot
     (`relativePlacementRotation`, the same helper the trackball previews with),
  4. subtract the layer's `worldOffset` and call `MicroField::sampleSdf`.
  `microFieldSolidAt(index, p)` is the single-field query; `microSolidAt` is
  the union. The headless check uses the single-field form so a neighbour
  0.3 m away cannot answer for the object under test.

## The sweep (`src/voxel/collision.cpp`)

- `sphereBlocked` samples **27 points** (centre, 6 faces, 12 edges, 8
  corners). A wall is at least one 0.1 m cell thick, so it cannot fit between
  samples. `kCameraRadius = 0.25f` — a point test lets the near plane cross a
  wall before anything refuses.
- `moveSphere` substeps at **half a radius** (≥ 2 cm, ≤ 32 steps). The substep
  is what stops a fast camera tunnelling through a one-cell wall.
- A refused substep **slides**: each axis is retried alone, largest component
  first, from the position the previous axis reached — so hitting a wall at an
  angle glides instead of stopping. A corner refuses all three axes
  (`stopped`).
- An **embedded start** (camera spawned in geometry, world loaded around it)
  applies the delta verbatim: a blocked start must never be a permanent trap.
  This is the escape hatch, not a collision failure.
- `cylinderBlocked` is the walker shape: centre + ring at `sides` angles ×
  `y0..y1` layers. The caller chooses the heights, so terrain is excluded by
  construction (see below). The walker passes **32 sides** (the helper's
  default is 10): at a 0.65 m footprint the default ring spaces its points
  0.41 m apart, so a 1-3 cell tree trunk could sit inside the footprint
  without touching a sample — the animal walked through the trunk (and could
  end up inside a hollow one). 32 sides → 0.13 m spacing, and 3 height layers
  because the band is only 0.1-0.45 m tall.

## Camera wiring

`App::updateCamera` saves `m_camera.pos` and lets `Camera::update` apply the
input. When the opt-in `m_cameraCollision` is on, it then resolves the
**delta** through `resolveCameraMove(before, pos - before)`; resolving the
delta (not clamping the result) keeps look/roll out of it and lets a diagonal
move slide along a wall. The **editor default is free flight** (no collision,
no terrain eject): `m_cameraCollision = false`, so `VF_NO_COLLIDE` only opts
*in* — `VF_NO_COLLIDE=0` enables the sweep. The **initial** placement (`--cam`,
`--shot`, the spawn) is never collided either way: a saved camera inside a
mountain must still open the view. Game mode does not use this path; its
player body always collides.

## Walker wiring

`microFootprintBlocked(index, offset)` builds the object's rest footprint in
world metres from `MicroField::solidMin/Max` (which **exclude** the grid's air
margin), using the **circumscribed** radius
`0.5*sqrt(wx²+wz²) + 0.02` — the behaviour turns the animal about its base,
so the footprint sweeps the diagonal, not half the longer side.

The predicate deliberately differs from the camera's:

- **Terrain is excluded.** The walker is ground-clamped to the heightfield, so
  a raised terrain cell is ground it climbs, not an obstacle. Only
  `cell.solid && cell.obj` (a world object such as a cabin wall) blocks.
- **Other micro fields block**, sampled at their current behaviour transform.
  This is the object-vs-object case: the alpaca must not walk through the vase.
- **Water blocks** when the ground under the footprint centre is below
  `WATER_LEVEL + 0.01`: the alpaca has no buoyancy state, so it does not stroll
  into the lake.
- The band tested is `base + 0.02` up to `min(0.45, 0.6·height)` — low enough
  for a fence or a wall foot, high enough that the ground it stands on never
  refuses the step.

The response lives in `App::updateMicroBehaviours`, **not** in
`MicroBehaviour` (a pure transform with no notion of geometry):

1. snapshot `offset`, `heading`, `gait`; run `b.update(dt)`;
2. if the candidate footprint is blocked, withdraw the step and run the
   **escape scan** (16 directions from the current heading, first rung = the
   frame's own step, later rungs = the footprint; a cached answer is reused
   until the pose moved / the body swung / the direction was reached / it
   timed out). A clear direction becomes a rate-limited `headingTarget`;
3. if every direction is blocked, `Graze` (`stateT = 0`) — retried when the
   state machine next chooses Walk;
4. **embedded recovery** (added 2026-12-04): if the pose the animal is
   STANDING in is blocked too — a spawn inside a hollow trunk, or a shape
   that closed around it — turning cannot help and the old step 3 pinned
   `Graze` every frame, so the animal froze forever. `microNearestFreeOffset`
   finds the nearest free pose (current pose, then 16 directions on 0.1 m
   rings up to 3 m) and the behaviour walks there at 1.4 m/s with the gait
   running, the heading facing out, and the probe suppressed until the
   footprint clears. See [[animal-gait]] for the measurement;
5. if it moved, **ground clamp, per hoof** (2026-12-09): each hoof tip
   (`MicroBehaviour::hoofTips`) posed, minus its skirt below the joint
   (rest tip height above the field's AABB bottom), against the terrain under
   **itself** (`terrainTopAt`, the CPU mirror of the shaded height texture;
   `patchHeightTexture` keeps it in sync after live stamps). `offset.y` moves
   by the tightest hoof's deficit + 0.002 m; a lifted swing hoof never binds.
   A `grazer` configured with all three numbers (`speed radius stride`) sets
   `followGround`, which corrects **both ways**, rate-limited to −0.02/+0.03 m
   per frame: an animal authored above the heightfield settles onto it instead
   of hovering. An unconfigured grazer (e.g. the hamlet alpaca, whose manifest
   says `behaviour: "stop"`) keeps lift-only, so an authored platform height
   survives. A rig with no legs (rigid scuttlers) keeps the older AABB rule —
   lowest posed AABB corner to the highest corner ground — exact for a single
   rigid box. The App also feeds the behaviour the terrain before posing:
   `groundAt` makes `legIK` plant each hoof on its own ground (corrected by
   the body's height error at the pivot, which vanishes at equilibrium), and
   slope pitch/roll targets — the terrain gradient across the stance, eased
   in `update()` — tilt the body onto the slope. Frozen/pinned poses and the
   studio target are excluded (determinism / stage floor).

   Invariants: the correction lives in `MicroBehaviour::offset.y` and is
   **not** overwritten by the gait bob (separate `gaitBob` channel folded into
   `renderOffset()` — and the RENDER upload must pass `renderOffset()`, not
   bare `offset`: legIK plants hooves in the renderOffset frame, so uploading
   `offset` rendered every walking hoof `|gaitBob|` high); all clamp maths is
   in the anchored frame (the loader shifted rig joints by `worldOffset`).

   The pre-2026-12-09 clamp ("lowest posed AABB corner vs highest corner
   ground + centre") is gone for legged rigs: measured on LighthouseIsle the
   phantom corner — empty AABB corners rotated by their nearest bone — dipped
   0.2–0.4 m below the real hooves (a grazing head chain drags the top-front
   corner through the floor; a swinging leg drags its bottom corner), holding
   every sheep/goat hoof 0.16–0.60 m in the air (`VF_TRACE_GROUND`). After:
   lowest-hoof clearance +0.002 m on all five animals.

A walker placed inside geometry IS special-cased now (step 4 above): the
nearest free pose is found and the animal walks out instead of grazing
forever. The headless check catches a regression twice over — a frozen walker
fails the "moved" assertion, and a walker still embedded at the end fails the
embedded check. See [[animal-gait]].

## What this does NOT cover

- **Static placement / Move-Apply overlap.** `commitMove` writes the manifest
  and reloads; it does not yet report "this vase now intersects the cabin".
  The oracle exists (`solidAt`, per-field queries) but the check is not wired.
- **Fur vs per-bone animation.** The rig animates the body per bone while fur
  cards are generated in the rest pose; collision reads the field's baked
  solids, so it follows the body, not the coat. See the
  [[micro-voxel-svo-overlay]] transform contract.

## Headless evidence

`VF_TEST_COLLISION=1` (implemented in `applyStartupEnvOverrides`, before the
first frame) drives the collision oracle and the shipping walker response and
logs `PASS`/`FAIL`. It does not require the editor camera's opt-in collision:
the camera-drop arm calls `moveSphere` directly, so the check is meaningful
with free flight as the default. The walker section counts only
`Kind::Grazer` as a walker (doors/rotors/flyers are mounted in the openings
they overlap), excludes water (the no-buoyancy rule, not an overlap), and
fails on the longest CONSECUTIVE sunken/embedded run plus any walker still
embedded at the end — a frame or two low on a slope is the clamp's rate limit
working:

```
collision check: camera drop from y=2.00: stopped at y=0.12
                 (fell 1.88 m, hit=true, inside=false)
collision check: micro 'micro/vase.vxw'   approach along (1,0,0): stopped 0.62 m in
collision check: micro 'micro/urn.vxw'    approach along (1,0,0): stopped 0.62 m in
collision check: micro 'micro/alpaca.vxw' approach along (1,0,0): stopped 0.62 m in
collision check: 1 walker(s), 600 steps: 0 sunken, 0 overlapping
                 (min ground clearance 0.002 m)
collision check: walker 2 ('micro/alpaca.vxw') moved 0.45 m
collision check: PASS
```

The moved distance is gait-dependent (0.45–0.65 m across rig revisions); the
assertion is only that the walker *advanced*, so a frozen body still fails.
**Current shipped state (2026-12-04):** `LakesideHamlet/world.json` gives the
alpaca `behaviour: "stop"` plus a static `pose`, so this check legitimately
logs `moved 0.00 m` / FAIL on the default scenery; the evidence block above is
historical. On LighthouseIsle the walker section is now clean — 600 steps,
`isle_goat_1` (authored inside the barn tree's hollow interior) escapes 2.76 m,
0 walkers embedded at the end, worst embedded run 45 frames (an escape
crossing the shell), worst sunken run 6 frames (the clamp's rate limit). The
page-level `FAIL` there comes from the **micro approach** arm, unrelated to
the walkers: the airborne gulls' and swinging doors' rest AABB centre is not
inside the object at its live behaviour pose, and the concave stair/gallery
meshes have a void at the AABB centre, so the camera sweep "fails to stop".
Do not read that as a walker failure.
A run with **zero active walkers now FAILS** instead of passing vacuously —
see the gotcha at the end of this page.

The camera starts 2 m **above** the camera so the drop actually travels (a
drop from a point already at its stop was a vacuous pass: `fell 0.00`). The
micro approach tests each field alone. The walker sim advances the real
`updateMicroBehaviours` 600 frames at 1/60, so a `--shot` taken with the hook
shows the walkers 10 s on — the check is the artefact, not the frame. Override
the step count with `VF_TEST_COLLISION_STEPS=N`. Run it under
`xvfb-run -a` with `VF_NO_OVERLAY=1` + `VF_OVERLAY_PATH=/tmp/...`
([[headless-render-mouse-safety]]).

The pure sweep is pinned by `tests/test_collision.cpp` (7 cases, 26
assertions): blocked axis refused, free axis slides, a corner stops the move,
an embedded start escapes, a zero delta never samples, and the walker cylinder
refuses a wall but not thin air.

## Gotchas

- **The bob and the clamp must not share `offset.y` (2026-11-29 floating
  sheep/goats on LighthouseIsle).** `MicroBehaviour::update()` used to end with
  `offset.y = bob`, so the ground clamp's accumulated correction was erased
  every frame: a clamp step of at most 0.03 m was added and immediately
  overwritten by a ±4 mm bob. The animals rendered at their authored `pos.y`,
  0.3–0.6 m above the terrain. The bob now lives in `gaitBob`, folded into
  `renderOffset()`; the rendered pose is unchanged, but `offset.y` is purely
  locomotion/clamp state. Pinned by `tests/test_micro.cpp` ("the gait bob
  never overwrites the ground clamp").
- **The clamp bottom must be a hoof, not an AABB corner (2026-12-09).** The
  shipped sheep/goats floated again after the Dec-8 gait rewrite: the clamp
  aligned the lowest POSED AABB CORNER to the highest corner ground. Corners
  are empty points; rotated by their nearest bone they dip far below any real
  geometry (measured phantom dip 0.11–0.40 m; lowest hoof clearance
  +0.16…+0.60 m on all five isle animals, `VF_TRACE_GROUND`). The fix is
  per-hoof (step 5) plus terrain-fed legIK/slope tilt, and the render upload
  passing `renderOffset()` (bare `offset` dropped the gait sink the IK had
  posed for: +~3 cm while walking). Pinned by `tests/test_micro.cpp` ("on a
  slope the hooves plant on the slope"): worst planted error 8 mm, flat
  control 142 mm.
- **The pose-aware bottom is computed in the ANCHORED frame.** The loader
  shifts the derived rig's joints by `worldOffset`; the clamp's AABB corners
  are already world metres. Converting them back to the field's local frame
  (the old `c -= origin + worldOffset`) made the nearest-bone test pick an
  arbitrary bone and `posedLowest` read ≈0.06 m instead of the animal's real
  base ≈2.4 m — the clamp then "lifted" an animal that was already standing.
  Symptom: `VF_TRACE_BEHAVIOUR` offsets hovering at +0.03 m rather than
  descending to the terrain delta.
- **`cellAt().solid` is the runtime truth** (`sdfRaw <= 0`); `.obj` is the
  world-object flag. The camera blocks on all solid; the walker blocks only on
  `.obj`.
- **Micro transform order is not negotiable**: Move preview → behaviour →
  rotation preview → `worldOffset`. The renderer applies behaviour outermost;
  a query that undoes it in another order collides with a pose that is not on
  screen.
- **`solidMin/Max` exclude the air margin.** Adding `origin + worldOffset`
  gives metres; adding the margin back would inflate every footprint by 2 cm.
- **`sampleSdf` outside the grid** must return the true box distance (see
  [[micro-voxel-svo-overlay]]); a sampler that returns 0 makes the walker
  believe every far point is solid.
- The walker ring test runs `microFootprintBlocked` **after** the steering, so
  a blocked candidate that the code failed to withdraw shows up in the
  self-check rather than only in a screenshot.
- **Zero walkers is a FAILURE, not a pass.** Every walker assertion is inside
  the per-walker loop, so an empty behaviour list logged `0 walker(s) ... PASS`
  — a vacuous green. It now logs an error naming the likely cause. That is not
  hypothetical: `writeManifest` emitted the layer keys it knew and **omitted
  `WorldLayer::behaviour`** (the loader read the key, the writer did not), so
  one app run rewrote `world.json` and erased the alpaca's walker. The writer
  now emits the key when set; keep that in mind for any new layer field —
  a loaded key that the writer drops survives exactly one run.
