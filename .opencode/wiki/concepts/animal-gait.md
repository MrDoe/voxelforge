---
title: Animal gait — planted feet, a lateral-sequence walk, turning, grazing, and the embedded recovery
tags: [micro-voxel, animation, gait, behaviour, collision, turning, grazing]
sourceRefs: [src/voxel/micro_behaviour.cpp, src/voxel/micro_behaviour.hpp, src/app/world/micro_objects.cpp, src/app/world/collision.cpp, src/app/frame/run_startup.cpp, tests/test_micro.cpp]
lastReviewed: 2026-12-04
---

# Animal gait — planted feet, a lateral-sequence walk, turning, grazing, and the embedded recovery

The walking animals (isle sheep/goats/crabs, the hamlet alpaca) are a micro
object whose skeleton is DERIVED from its own voxels ([[micro-voxel-svo-overlay]]).
`MicroBehaviour::update()` owns the locomotion transform; `animateBones()`
poses the derived rig from ROLES (spine/leg/neck/head/tail), never from a
hand-written bone list, so a newly imported animal animates too.

## The four beats are a lateral sequence, not a pace or a trot

A walk is four distinct hoof beats, a quarter cycle apart — left-hind,
left-front, right-hind, right-front (camelid walking; Pfau et al. 2011). The
beat is read from each leg's own geometry: its end of the body
(`dot(bone.a, rig.forward)` vs the rig centre) and its side
(`dot(bone.a - centre, side)`). The old code paired same-side legs (a pace) and
the comment claimed a lateral sequence; the geometry and the code now agree,
and three feet are down at any time.

## The stance hoof PLANTS

Each leg is ONE rigid segment (hip → hoof), so the only lever is the hip
angle. The cycle is split into a 64 % stance and a 36 % swing:

- **stance**: the hip angle sweeps LINEARLY from −A to +A, chosen so the hoof
  moves backwards relative to the body by exactly the distance the body
  travels while it is down:
  `2 · legLen · sin(A) = stride · duty`, i.e.
  `A = clamp(0.5 · stride · duty / legLen, 0.10, 0.55)`.
  The world position of the hoof is constant for that phase — it plants
  instead of skating. A longer stride/longer leg gets a proportionally
  different sweep, which is why the amplitude is per-leg, not one constant.
- **swing**: a quick eased return from +A to −A (smoothstep), which lifts the
  foot through its arc and carries it forward.

The gait phase advances with the DISTANCE travelled (and a turn contributes a
`|yaw| · 0.35` metres-equivalent so turning in place steps), so the rhythm does
not change with speed.

A rigid leg cannot shorten, so the hoof necessarily arcs; the App's ground
clamp follows the lowest posed AABB corner ([[collision]]). The stance match is
what removes the ice-skating; it does not pretend to be a knee.

## Turning is a step, a bank and a head lead

A yaw-only turn reads as a spin about a vertical pole. Three signals are
derived from the same wrapped yaw delta:

- `turnLean`: the body banks INTO the turn (roll about the forward axis,
  eased from the yaw rate, capped at ±0.16 rad);
- the inside legs take the shorter stride (`angle += turnLean · 0.9 · side`);
- the head LEADS the turn (`headTurn` toward the pending heading target, or
  the smoothed yaw rate; the neck links share the yaw so the neck curves).

Only the body's LOCOMOTION yaw is stored; the lean/head are cosmetic and live
outside `offset`/`heading`.

## A grazer eats for a good stretch

`walkSeconds()` = 5–11 s, `grazeSeconds()` = **12–20 s** (was 3–8 s), seeded
per animal so a flock is not in lockstep. The state machine timer and the bow
blend are ONE implementation, `MicroBehaviour::grazeBlend()`: the neck cannot
straighten while the state still says Graze. A `Command::Graze` holds the bow
indefinitely; `Command::Stop` stands (stateT is pinned at 0).

## The embedded recovery — the "walked into a tree trunk and froze" bug

Measured 2026-12-04 on LighthouseIsle: `isle_goat_1` is authored at
`(-17.19, 1.1, -12.03)`, **inside the barn tree's hollow interior**
(`isle_interiors.vxw`, 467 object cells inside its footprint band), 0.6 m above
the terrain. The collision response probed the *candidate* step, withdrew it,
scanned 16 directions — all of which start inside the same solid — found no
clearance, and set `Graze` with `stateT = 0` on EVERY blocked frame. The goat
treadmilled in place forever (181/181 frames blocked, 0 m travelled; the legs
kept moving, which reads as "walking up the trunk and getting stuck").

A second, contributing bug: the walker's `cylinderBlocked` used the helper's
default 10 rim samples, which at a 0.65 m footprint are 0.41 m apart — a 1-3
cell trunk could sit inside the footprint without touching one, so animals
walked *through* thin trunks (and into hollow ones). The probe now uses 32
sides (0.13 m spacing).

The fix for the frozen animal is an explicit **embedded** case:

1. The response probes the pose the animal is STANDING in
   (`microFootprintBlocked(i, prevOffset)`), separately from the candidate.
2. Only then does it call `App::microNearestFreeOffset()`: the current pose
   first, then 16 directions on 0.1 m rings up to 3 m (one world voxel is the
   finest escape a marginally embedded footprint needs). This runs only when a
   walker is already inside geometry, so it is a one-off recovery, never a
   per-frame tax.
3. The free pose is stored on the behaviour (`escapeValid`/`escapeTarget`).
   `update()` walks there at 1.4 m/s **with the gait running and the heading
   facing the way out**, and the App suppresses the normal probe/scan/graze
   while the recovery owns the pose. The ground clamp still follows the
   terrain underneath.
4. On arrival the flag clears and the normal response resumes. The WANDER HOME
   follows the escape (`homeOffset = offset`) — kept separate from `offset`
   because `offset` is the world transform: zeroing it would teleport the
   animal back to the authored placement (measured: the goat popped back into
   the trunk and re-embedded). The pull now targets the home instead of the
   authored origin, so the animal is not dragged back into the shape.
5. A pose that is still embedded (e.g. an escape path through a thick shell)
   re-searches.

Result on the isle: `isle_goat_1` moved **2.76 m** in 600 steps and 0 walkers
were embedded at the end. A blocked STEP is not an embedded pose: the response
still withdraws it, so a walker facing a wall turns away instead of walking
into it.

## Headless evidence

- `tests/test_micro.cpp` pins the gait and the state machine directly:
  - the four leg angles are not a shared swing (four beats);
  - the beat-0 leg's angle is monotone through stance and monotone back
    through swing (the planted sweep);
  - a longer stride asks for a larger sweep;
  - the auto graze lasts 12–20 s and reaches a bow > 0.9;
  - a turn banks the body and leads with the head.
- `VF_TEST_COLLISION=1` on the isle: the walker section now reports
  `0 embedded at the end`, and the summary distinguishes the longest
  **consecutive** sunken/embedded runs (the ground clamp is rate-limited, so a
  frame or two low on a slope is the limit working, not a failure). The gate
  counts only `Kind::Grazer` as walkers — doors/rotors/flyers are mounted in
  the openings they overlap, and water is the no-buoyancy rule, not an
  overlap.

See [[collision]] for the oracle and the transforms, and
[[micro-animation-cpu-cost]] for the scan's cost history.
