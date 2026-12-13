---
title: Animal gait — planted feet, a lateral-sequence walk, turning, grazing, and the embedded recovery
tags: [micro-voxel, animation, gait, behaviour, collision, turning, grazing]
sourceRefs: [src/voxel/micro_behaviour.cpp, src/voxel/micro_behaviour.hpp, src/app/world/micro_objects.cpp, src/app/world/collision.cpp, src/app/frame/run_startup.cpp, tests/test_micro.cpp, scenery/LighthouseIsle/micro/sophia_stand.anim]
lastReviewed: 2026-12-12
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
(`dot(bone.a - centre, side)`). Two or three feet are down at any time.

**A beat is SUBTRACTED from the clock** (`u = gait/2pi - beat`): a hoof lands
when its `u` wraps to 0, so a beat added to the clock lands EARLIER, not later.
Added, the code ran the order backwards (left-hind, RIGHT-front, right-hind,
LEFT-front, a diagonal sequence) while the comment named the lateral one, and
no test looked at the order (fixed 2026-12-08, the user saw it). The test
"walks in a horse's order" records the landings. The trot beat of the front
right is 1 rather than 0, so easing into a trot shifts each front leg a quarter
cycle.

## The rig must be PLACED whole (`placeMicroRig`)

The app moves a derived rig to where its object stands. Until 2026-12-08 it
moved the bone segments and left `rig.center` in the object's own frame. The
gait tells front/hind and left/right by comparing hips with the centre, so
every leg of an isle sheep read as hind-left: **all four stepped together**.
`footArm` came out at 11.7 m instead of 0.26 m, so any turn raced the legs
(about 30x too fast). Both were reported by the user more than once; the tests
used unplaced rigs and passed. Test gait rules on a rig placed far from the
origin, and check in the running game.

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

## Planted feet are LOCKED; the leg reaches them (2026-12-08)

Measured on the isle sheep rig before this (straight walk, 60 s): a "planted"
hoof slid 0.19 m on average (0.71 m at worst), rose 21 cm in its swing, and
often only one foot was down. Three causes: the leg bone ran corner to corner
of the leg's bounding box (12 cm slanted back, up to 10 cm out), the stance
sweep about the hip lifted the hoof `L(1-cos A)` and could not plant it, and a
per-leg turn phase (`yawTotal * arm`) cycled one side's legs fast and the other
side's backwards on every wander curve.

Now (after animated-asset-skill's rules: an explicit foot path, a two-joint
reach, a numeric plant check):

- **The rig** splits each leg at the knee (front, 50 % down) or hock (hind,
  42 %) into `Leg` + `LowerLeg`, appended after every other bone (clip ids
  keep their meaning), and the leg runs down the cluster's MIDDLE (cache v7).
- **`MicroBehaviour::legIK`** poses a two-part leg by reaching its hoof:
  abduction about the forward axis, then law of cosines in the leg's plane;
  the front knee points forward, the hind hock back. Targets are put into the
  spine's frame, so a grazing bow keeps the hind feet down.
- **A planted hoof is locked in the WORLD** (`Foot::at`, on the ground at
  `F.y + offset.y`) until its phase lifts it; the swing goes from where it
  lifted to `home + dir * (still + half)`, `half` = half the way its own spot
  travels in a stance (`Foot::cycle`, measured from the spot's motion and the
  gait advance, so the outside of a turn takes longer steps). A landing foot
  keeps the spot its swing reached; a new foot stands under its hip.
- **The body sinks** (`gaitBob`) as far as the planted feet need (`footDrop`,
  planned for where each foot will be at the end of its stance and where a
  swinging one will land, from the hip's bowed height, with the solver's own
  reach `kReach` = 99.5 %), set before the feet are posed in the same frame.
- **Out of reach** by a few mm the target is drawn towards the hip (the hoof
  hovers a hair, it does not slide); more than 1 cm (a teleport, a stride
  change) the spot is moved once to the edge of the reach.
- **One gait clock**: `gait += way / strideEff`, `way = hypot(body step,
  |yaw| * footArm)`, `strideEff` from 0.35 x stride (turning on the spot:
  short quick steps) to the walking stride. `clockIdle` (eased) brings a foot
  caught in the air down at its spot when the clock stops.
- **Turning**: every wanted yaw rate is capped at `maxTurn`; the wander bends
  the path in curves of `pace / 2.5` rad/s (a few metres), a pull at most
  `pace / 0.8`; grazing, the wander is a fifth (it stands and eats).
- A pinned pose (`VF_TEST_BEHAVIOUR_FREEZE`) has no history: `footLock` is
  off and the analytic stride is used.

Measured after (tests/test_micro.cpp "planted hooves stay put", 30 s each):
straight walk 0.1 mm mean slip, roaming 2-3 mm; planted hoof within 1 cm of
the ground (8 mm once while setting off, otherwise < 1 mm); two or three feet
always down; 0.35 steps/s per leg at 0.18 m/s (was 0.73 on curves).

## Grazing shuffles, flocks, curiosity

- A grazer shuffles on every ~6.5 s (1.4 s of slow steps at 0.35 x speed, head
  down, at 0.6 x the stride).
- `grazer ... flock NAME`: `App::updateMicroBehaviours` fills a `FlockView`
  per animal from last frame's poses (mates within 25 m). The wander circles
  the mates' middle (keep distance 1.2 + 0.6 per mate) with the home only as a
  long leash (2.5 x radius); a mate under 1 m gets room; a grazer that has
  eaten 35 % of its time follows a mate that walks off; one left behind keeps
  walking. A fright spreads only while the mate's `fleeLeft > 2.4` (its first
  moments), so it cannot echo back and forth.
- `grazer ... curious` (the goats): a quiet player within 7 m is interesting
  for 9-14 s; the animal walks over at 1.6 x speed, stops at 1.5 m and
  watches, then is bored for 30-50 s. Running at it still frightens it.
- Fleeing is 5 x speed at a trot (diagonal pairs, 48 % duty, strides 1.6 x).

## A conversation hold, and one-shot clips that end

A *talking* character must not wander off mid-sentence, and a seated one must
still turn to the speaker. `MicroBehaviour::converse(to)` refreshes `talkLeft`;
while it lasts `update()` holds the Graze stance (standing still, zero step)
and turns the WHOLE body toward the speaker through the rate-limited heading
target. The hold deliberately bypasses `notice()`'s curious/command/clip
guards: in clip mode the clip still owns the bones, but the locomotion yaw is
ours, so a seated actor facets the player instead of ignoring them. The game
binding (`App::updateMicroBehaviours`) feeds it only for the manifest layer
named "sophia" while a dialogue plays (a voice line sounding OR an authored
message on screen) and the player is within 8 m; it expires on its own.

A TIME-clocked clip with `loop: false` is a one-shot motion primitive: when
`clipTime` reaches its length, `update()` ends it (`startClip(nullptr)`) and
hands the stance back to the gait in the Walk state. The shipped instance is
`sophia_stand.anim` — the sit keys reversed over 1.1 s. The default (first,
looping) clip is not restarted after a release: `clipReleased` is carried
across micro reloads in-process, and the game's persistent `stood:<file>`
flag (written by a `stage: "stand"` effect) keeps a saved game on her feet
across processes. Looping clips are byte-identical to before.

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
