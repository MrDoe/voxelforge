---
title: Posing a micro layer in the world editor, saved as an animation
tags: [micro, pose, animation, clip, editor, rig, sophia]
sourceRefs: [src/app/ui/panel_world.cpp, src/app/edit/transform.cpp, src/app/frame/run_hooks.cpp, src/voxel/micro_clip.cpp, src/voxel/micro_clip.hpp, src/app/app.hpp, tests/test_micro.cpp, scenery/LighthouseIsle/world.json, scenery/LighthouseIsle/micro/sophia_sit.anim, AGENTS.md]
lastReviewed: 2026-12-11
---

# Posing a micro layer in the world editor, saved as an animation

Position (per-layer `pos`/angles, Apply) already lived in the World panel.
Bones did not: posing a rig meant the `--anim` studio, and a tuned pose could
only persist as a manifest `pose` array of flat quads. The World panel's POSE
group closes both gaps for the normal editor run, and "Save as animation"
turns the pose into data that outlives the array.

## The pieces

- **POSE group** (World panel, micro layers only): bone picker (name + role),
  RX/RY/RZ drags in degrees, live preview straight into the behaviour's
  `poseRot` (no rebuild; the draft lives in `App::m_poseDraft` because
  re-reading the manifest every frame would snap a drag back, and extracting
  euler angles out of the preview matrices is lossy). Apply writes the
  manifest `pose` and rebuilds the micro object (milliseconds); Clear removes
  it. Preview also forces command Stop, mirroring what the loader does for a
  manifest pose.
- **Save as animation** (`App::savePoseAsAnimation`, same entry point as the
  panel button and the headless hook): builds a one-key `MicroClip` from the
  pose (`microClipFromPose`: one Step-eased key per nonzero bone at t=0, bone
  ids from the rig with the index+1 fallback sample uses), writes
  `micro/<stem>_<name>.anim` (temp+rename), attaches it to the layer's
  `clips`, and **clears the pose array** — the clip is the single source of
  truth afterwards (a surviving array would be dead weight: the clip path is
  checked first in `animateBones`).
- **Playback is the existing first-clip default**: `loadMicroObjects`
  auto-starts the first clip (`world-format.md` documented the intent; the
  code now does it). No new manifest key, no writer change, and no behaviour
  change for layers without clips (none shipped — the directory had no
  `.anim` files before this).
- **Headless gate**: `VF_TEST_SAVE_ANIM="layer[,clip]"` runs the same save
  path before the shot, so the UI-only feature is measurable. AGENTS.md lists
  it with the other hooks.

## Why a clip equals the pose (not approximately)

Both constructions go through `boneEulerMatrix` (Rx * Ry * Rz): the manifest
loader's lambda is provably the same matrix pattern, and `poseRotFromQuads`
is the one shared helper both the panel preview and the clip builder use.
`sampleTrackEuler` holds a lone key for the whole clip, so sampling is
t-independent. `tests/test_micro.cpp` pins it: sample-at-0/0.37/1 equals the
pose path bit for bit, plus the serialize→parse round trip and the stable-id
rule.

## Dogfood: Sophia's sit (2026-12-11)

Her hand-tuned sit (thighs −90°, shins +10°, placement −1.12 on the beach
sand) was migrated pose-array → `micro/sophia_sit.anim` via the hook, then
shot A/B at the same camera: full-frame diff 2.35 % / her-box 0.40 % against
a same-binary rerun floor of 0.31 % / 0.23 %. The residual is scattered
single pixels (no surviving cluster at 40×14 — a silhouette shift would read
as a solid edge) plus one background-animal displacement from the extra
rebuild's frame-clock shift; the construction above is why the verdict is
equality, not the pixels. Gallery: `tests/screenshots/sophia_sit_pose.png`
vs `sophia_sit_clip.png`.
