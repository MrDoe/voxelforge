---
title: Sophia pathfinding
tags: [sophia, walk-path, astar, game, locomotion]
sourceRefs: [src/game/walk_path.cpp, src/game/walk_path.hpp, src/app/game/sophia_mind.cpp, src/app/world/collision.cpp, src/app/world/micro_behaviours.cpp, tests/test_sophia.cpp, tests/game/sophia_course.script, tests/game/sophia_follow.script]
lastReviewed: 2026-12-17
---

# Sophia pathfinding

Sophia walks orders (come/follow/errands/fire seat) along a searched way:
`vf::game::findWalkPath` (A\* on a 0.5 m grid over the live `gameSolid`
oracle, string-pulled), driven by `App::sophiaWalkTo` in
`src/app/game/sophia_mind.cpp`. Three layers each had a "stuck" bug; all three
are fixed and pinned.

## 1. The search was plan-only — and single-layer

- **Height-blind reach.** "Reached" and "nearest" measured plan distance
  only, so the cell *under* a loft floor counted as arrived and the search
  stopped beneath the room. Fix: `findWalkPath(..., goalY)` — the metric is
  plan distance + |ground − goalY| (NaN = any height), the shortcut check
  and `sophiaWalkTo`'s arrival require the height to match within 0.6 m, and
  the A\* priority uses the same metric when height-aware (otherwise the
  6000-cell budget is spent wandering the ground floor;
  `kLean` interpolation unchanged).
- **One ground per cell.** `seen` was keyed by (x, z) alone: a cell first
  reached under a deck (ground 0.5) claimed the cell forever, so the same
  cell on the deck (2.5) could never be generated — no stair ever reached
  the floor above. Fix: key by (x, z, height band ≈ 2×stepUp), with a
  footing cache keyed by (cell, parent-height band) so the solid-test count
  stays in budget (the "asks sparingly" test: wall detour ≈184k < 200k).

Pinned by `walk path: a goal on a deck is not reached under the deck` in
`tests/test_sophia.cpp` (plan-only stops under the deck; height-aware goes
round and up the ramp).

## 2. Arrival was plan-only in the mind — the doorway freeze

`come` completed on plan distance < 1.6 m (`toHim`), and `follow` idled on
plan < 1.9/2.6 m. Passing *under* the player (loft above, doorway below)
finished the order mid-threshold; the embedded recovery then dumped her
outside the door and the attention/converse hold froze her there facing the
player — measured: offset bit-frozen, heading → player plan direction, no
"DONE" path fired. Fix: every plan-distance completion also requires
|her feet − player feet| ≤ 0.6 m (`dyHim` in `sophiaMindSteer`: come,
follow, job Returning). `sophiaWalkTo`'s own arrival was already
height-gated.

## 3. Path exhaustion pushed into walls

When a searched path ran out far from the goal she kept heading straight at
it forever. Fix: at the nearest reachable cell (path exhausted, < 0.45 m
from the back) a far goal now ends the walk (stand at the barrier); an
empty path ends it after 6 s without progress. Near the goal (< 2.5×arrive)
the final straight push remains (seat step). Turns also slow her to
0.7 m/s within 1.2 m of a turn point — at full stride the wide turn
overshot string-pulled corners into the obstacles the way avoids (the
overshoot is what put her into the door leaf in the freeze above).

## What she still cannot do

Her ground clamp was `terrainTopAt` (heightfield only): she sank through
every floor above it. Fixed for Sophia only (see below); animals keep the
terrain clamp.

## Stairs (support surface, 2026-12-13)

`App::supportTopAt(x, z, nearY, skipMicro)` returns the highest standable
surface in a window about her current bottom (+0.45/−1.05 m): world store
cells (foliage mat 8 excluded — a canopy is not a floor), every micro field
except herself / the player body / swimmers (stair flights are micro
meshes), with the smooth heightfield winning inside the window and as the
out-of-window fallback. Wired into Sophia's per-hoof clamp, AABB fallback,
slope feed and legIK `groundAt` in `micro_behaviours.cpp`; animals are
unchanged. She now climbs the barn's lower flight to the gallery reliably
and the upper ship-stair flight when the search phases allow (trace:
feet ≈10.8 m in the upper room in one run, gallery stand in others).

Search side: a goal floors away from her feet switches `findWalkPath` to
fine rules (cell 0.25 m, stepUp 0.55, 16000 cells) — the upper flight rises
0.25 m per 0.2 m tread = 0.625 m per default cell, more than the default
stepUp, so the coarse grid can never climb it at any budget. And the
straight push at a path's end is now height-gated: pushing across a floor
boundary slid her down the next flight in a gallery↔ground oscillation;
at a height miss > 1 m she re-searches from the new floor first, then
stands (order ends) instead of pushing.

## Opening doors herself, and asking him along

When a searched way ends short of the goal (exhausted/empty) and a closed
hinge door is near, she makes the doorstep a sub-goal (`SophiaMind::
doorGoal`), walks there in the same walk machinery, toggles the door
(`App::toggleDoor`, group-wise), and invites the player: message +
chat line "Come with me — through here." (`sophiaUtter`), facing him
(`converse`), standing at the step until he is within ~3 m or 10 s pass
(`doorWait`), then through. One door per cooldown (4 s); only on an order,
never while wandering. A 1 m doorway can fall between two 0.5 m grid
centres (passable band narrower than the spacing — run-to-run phase luck),
so `findWalkPath` gained a third, thread-through attempt at
0.7×tight radius when both wider searches miss the goal.

Doors evidence (closed-door legs, both leaves observed opening by her):
barn_back in one run, barn_front in another; arrival inside 1.7–2.1 m.
Post-order wander can still carry her out through decor window openings
(windows are non-solid for everyone) — she then sinks to the terrain
(foliage excluded from support) and can re-enter through a door she opens
herself. ## Evidence

Adversarial script (`/tmp/opencode/sophia_stuck.script`, 49 steps, PASS):
beach → cottage interior (1.41 m), out of the cottage (2.20 m), through the
opened barn doors to the ground floor (0.82 m; was frozen at the door,
4.09 m), deep jungle east (1.64 m), volcano slope SE (1.54 m). Baseline
`tests/game/sophia_check.sh fire|orders` green before and after.
Door-prompt aiming trap found en route: aim at a leaf centre, not the seam
(`aimedDoor` marches the ray; the seam gap passes). Doors/self-open legs:
`/tmp/opencode/sophia_doors.script` (closed barn doors, self-open + invite +
arrival inside; loft leg plan-near).

## Vertical jitter — support discontinuity (measured, fixed)

Walking traces (`VF_TRACE_BEHAVIOUR` + `VF_TRACE_GROUND`, behaviour 9):
offset.y changed by exactly the clamp rate limits (−0.02/+0.03 per frame)
on the median walking frame, with 2431 up/down sign changes — the clamp was
saturated chasing a discontinuous support. Hoof deficit alternated
+0.027/−0.023 at stride frequency: `supportTopAt` flipped between the
smooth heightfield and the store's voxel staircase (~0.1 m above it) foot
by foot. Fixes in `supportTopAt`:
- only a surface **>0.12 m above the smooth heightfield** replaces it
  (real structure: treads, floors, thresholds; pebbles and terrain cells
  never do);
- world cells return their **exact top**, micro fields are **bisected** to
  their SDF surface (was a 0.05 m scan + 0.025 fudge).

After: median |dy|/frame 0.020 → 0.0011, sign changes 2431 → 282 (residual
±0.01 corrections at stride frequency, sub-visible), hoof deficit mostly
±0.000–0.01.

## Progress monitor + sidestep (stuck in front of obstacles)

On a searched way she could still stall facing an obstacle the disc
checks missed (threshold, leaf edge, stone on a grazed segment): refused
steps, heading fight between the obstacle scan and the path target —
jitter in place while re-searches handed back the same way. `sophiaWalkTo`
now measures her centre displacement over rolling 3 s windows; under
0.35 m while meant to be walking (and >2×arrive from the goal, not in a
door invite/sub-goal) it takes a **sidestep sub-goal** (`detourGoal`):
candidate points 1.1–1.5 m out at ±55°/±90° (probed for support + body
room along the way and at the point), walks there, then searches the real
goal afresh. The path-exhausted give-up tries the same sidestep before
ending the order. Proven at the locked generator-house door (not a hinge,
so no self-open): "sophia sidesteps an obstacle she stalls at".

## The player cannot stand on her

`gameSolid`'s plain micro loop made Sophia's field solid everywhere, so
the player landed and stood on her head/shoulders. Her field is now
excluded from that loop; she enters solidity only through the animal
keep-out wall (cylinder at her centre, `microAnimalAt`), and the
inside-test gained a below-feet sample so hovering over her shrinks the
keep-out instead of floating at the test's 2.2 m cap — the player falls
*through* her volume to the ground (brief clip) rather than standing.
Verified by drop test (`expect height` after falling onto her spot).

## Pace, glance, yield, wave (2026-12-14 rounds)

- **Smoothed pace** in `sophiaWalkTo`: target speed eases in on approach
  (<3 m), around turns (0.7 m/s) and on steep support (stairs, capped
  0.85 m/s — measured stair gait rate −33 %), actual speed rate-limited
  (accel 2.2, brake 4.0 m/s²) instead of instant 1.8↔1.2 switches.
  Heading-vs-velocity lag measured median 0.2° (p99 2.8°) — no strafing.
- **Glance**: passing within 4 m of the player on her level, her head yaws
  toward him (≤0.7 rad, behaviour-side `hasLook` glance branch winning
  over the lead-the-turn default) and pitches to his eyes — set in
  `micro_behaviours.cpp` near-player branch, consumed in
  `MicroBehaviour::update`/`animateBones`.
- **Yield**: if the player steps into her path (<0.6 m, same level, goal
  farther than arrival), she stops instead of walking through him; the
  progress monitor/wait logic then detours or resumes when he moves.
- **Wave on invite**: while waiting at a self-opened door with the player
  >3.5 m away, she plays the wave clip (beckoning) — the clip-clear in
  `sophiaWalkTo` exempts it while `doorWait > 0`. If the player is already
  beyond the leaf (plane-side test), there is no invitation wait, only a
  1.6 s swing-settle before she searches through.

Freeze note: `pinPose` with a clipTime pinned past the end now also
releases LOOPING clips at the freeze application site (the beach sit
otherwise poses every frozen gait identically — measured identical
frames; after the fix, gait phases differ by 8–10k px in her bbox).

## Follower hardening (2026-12-15): pure pursuit, keep-last-good-path, reactive avoidance

Measured on the obstacle course (`tests/game/sophia_course.script`,
trace-analysed 3 s displacement windows): the remaining stalls were
follower/search interactions, not search failures.
- **Pure pursuit**: heading aims at a carrot on the path polyline
  (lookahead 0.55 + 0.35·speed, clamped 0.7–1.35 m) instead of chasing
  the next turn point — corner overshoot into the searched-around
  obstacles (and the swing back across the segment) is gone; heading-vs-
  velocity lag median 0.2° stays.
- **Keep-last-good-path**: a re-search (goal moved / stuck) only replaces
  the current way if its back point scores better on the height-aware
  metric (or the old way is exhausted/empty). A worse/empty re-search
  previously overwrote a working route and handed her to the obstacle
  response mid-segment (doorway stalls/jitter). Step index is preserved
  when the old way is kept.
- **Reactive avoidance**: before committing the heading, her own
  footprint is probed 0.55 m ahead along it; if blocked, the heading
  bends ±0.65 rad toward the free side (scored by alignment with the
  path direction) at ≤0.9 m/s — she steers around missed corners and
  moved obstacles immediately instead of walking in and fighting the
  scan/withdraw cycle. Doorway threading unaffected (probe is inside
  the disc the search already cleared).
- Anti-push sidestep only when genuinely far (plan-close wrong-floor
  arrivals stand instead of sidestepping away from the goal spot).

Course result after: all legs PASS (jungle, volcano, cottage door +
threshold sidestep, loft, beach return), embedded escapes 13→9 per run
(thresholds; all recovered), no mid-route zero-displacement windows
(only legitimate stands: invite/arrival).

## 2026-12-17: one navigation body, segment-only tracking, robust recovery

The remaining stalls were consistency failures between `findWalkPath`,
`sophiaWalkTo` and the animal obstacle response:

- **One navigation body.** `kWalkBodyRadius = 0.22` (Sophia's scaled model
  width is 0.44 m) is shared by the planner (`WalkRules::radius`), the
  collision probe (`App::sophiaFootprintBlocked`) and the movement gate.
  `planWalkPath` returns `{points, reached, metric, alreadyThere}`; a
  doorway missed by the coarse grid is retried on a finer grid with the
  SAME radius, never a thinner body (the legacy `tight`/thread radii are
  gone).
- **Same footprint, same band.** `sophiaFootprintBlocked` samples a
  FILLED disc on the same 0.10 m world column grid and heights as
  `Room::column` (centre+rim sampling missed a 0.10 m post inside the
  disc), uses `b.pivot.y + offset.y` as foot height (a glTF layer's field
  box origin is ~0.2 m off), checks water against the support surface
  rather than terrain under a bridge, and takes the adopted route's
  `stepUp` (0.45 coarse / 0.55 fine rules). The generic animal
  centre+rim circumscribed-box probe remains for other animals.
- **One steering authority.** While `sophiaWalkTo` drives, the generic
  animal obstacle scan is disabled; movement collision only refuses the
  step and sets `pathBlocked`. The search starts at her actual feet
  (clamped up to the current support) instead of the voxel staircase top
  or a sitting-clip below-ground pose. Blocked steps force an early fresh
  search; a complete plan supersedes a partial one, and a closer partial
  end is adopted at a 0.05 m margin.
- **Segment-only route tracking.** `followWalkPath` projects onto the
  current segment and aims a lookahead ONLY along that segment (never
  across a bend). Off the line by >0.12 m she aims back at the
  projection. Crossing corners had drifted her 0.4 m into unvalidated
  space.
- **Full-circle local avoidance.** When ahead is blocked, a full-circle
  fan scores free directions by forwardness, holds a side briefly via
  `avoidHold/avoidSide`, retries nearer probe distances, and when hemmed
  in records a heap/forces a fresh plan instead of freezing. A blocked
  doorstep approach now also takes the sidestep/replan path.
- **Doorstep on the exterior swing side.** The old step was Sophia
  clamped into the leaf's expanded AABB; a southeast corner approach
  selected the northeast box corner — INSIDE the cottage — so reaching
  the "doorstep" depended on walking through a non-solid decorative
  window, which varied with radius/phase. The step is now derived from
  the hinge + `openAngle` rotation (exterior side of the leaf), offset
  along the door tangent, and validated with the nav footprint. Open
  passage through a door is still checked by the normal route search.
- **Navigation-footprint escape.** `microNearestFreeOffset` gained the
  nav-body probe parameters; using the animal low-band footprint for a
  nav-owned Sophia returned a 1 mm "escape" under an overhead branch,
  re-embedding her every frame.
- **Tests.** Three new walk-path cases pin the full-radius doorway on a
  finer grid, `reached` vs nearest-shore, and segment-only follower /
  cross-track. Full `tests/game/sophia_course.script` PASS all five legs
  (A 1.54, B 1.54, C 2.92, D 0.99, E 1.96 m; 36 steps), including
  self-opened cottage/barn doors and the gallery→beach return. A paced
  continuous-follow script over the beach/jungle track also PASSes
  (2.20 m at final check, 19 steps) after the step-up band was moved to
  `stepUp + 0.06` to match `footing`'s `+0.05` edge tolerance (a 0.50 m
  rock was allowed by the planner but clipped by the old `+0.03` band,
  freezing her every blocked frame).

See [[concepts/collision]] and [[concepts/animal-gait]].
