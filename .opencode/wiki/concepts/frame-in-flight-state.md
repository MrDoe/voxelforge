---
title: Frame-in-flight render state (Vulkan)
tags: [rendering, vulkan, frame-in-flight, depth, hiz, race, turning]
sourceRefs: [src/app/frame/record_headless.cpp, src/render/splat_pass.cpp, src/render/splat_pass.hpp, src/app/app.hpp]
lastReviewed: 2026-12-03
---

# Frame-in-flight render state

VoxelForge runs `kMaxFramesInFlight = 3` (`src/app/app.hpp`) with per-slot
**command streams** (`m_drawCmds[3]`, `m_selBufs[3]`, `m_waterCmds[3]`,
`m_cullSets[3]`) but **single** render state: `m_depth`, `m_hiz`, and one
descriptor set `m_set` holding the frame-mutable splat UBO, brush hover,
selected-owner rotation, occlusion params, frustum planes, the compaction
indirection and the Hi-Z sampler.

## The artifact it produces

A band of pure sky (about 20% of the viewport) on the leading edge while
turning; it lasts for the duration of the turn and heals the moment the
camera stops. Only the sky and the micro objects remain in the band — world
splat geometry is missing.

## Why

The splat base pass `EQUAL`-tests against the depth the depth prepass wrote.
With two or three frames in flight, frame N+1's prepass clears and rewrites
the same `m_depth` image while frame N's base pass may still be reading it.

- Camera still: consecutive depth buffers are identical, so the overwrite is
  harmless.
- Camera turning: the two views' depths differ, the `EQUAL` test fails exactly
  over the differing band, and those pixels keep the sky.
- The micro pass survives because it composites by a distance comparison
  against `gpos`, never that depth — hence "only micro objects are rendered".

The Hi-Z pyramid and the cull's planes/occlusion/compaction are the same class
of shared state; a newer frame's pyramid can also over-cull an older frame's
surfels.

## Why the selftest misses it

`--selftest` turns the camera once (20°) and then renders frames 31–34 with a
**static** camera. Even if a later frame overwrites the depth, the values are
identical, so the gate reads ~0.0%. A reproduction needs a *continuously
moving camera* with every frame read back — a single-step turn followed by
static frames is blind to this class.

`VF_NO_OCCL=1` and `VF_NO_GPU_CULL=1` do **not** fix it: the base pass still
`EQUAL`-tests against the shared depth.

## Fix (2026-12-03)

`App::waitFrameSlot()` (`src/app/frame/record_headless.cpp`) now also waits the
fence of the frame submitted **immediately before** the one being recorded, so
the renderer runs one frame in flight: no later prepass can clear/rewrite
state an earlier frame still reads. It serializes CPU/GPU overlap; the
throttle is the record time, small for this GPU-bound renderer.

Proper follow-up: per-slot depth and Hi-Z images plus per-slot cull state
(or slot-offset buffers with the slot in the push constants), then the extra
wait can be dropped. Same hazard family as the swapchain semaphore fix
(`3a94ab6`) and the "stop rewriting descriptor sets that frames are using"
fix (`829293e`).

## Resolved 2026-12-12

The wait moved from `waitFrameSlot()` to just before `vkQueueSubmit`
(`App::waitPreviousSubmit`), so ONE GPU frame is in flight while the CPU
records the next: frame time is `max(CPU, GPU)`, not `CPU + GPU`. No per-slot
IMAGES were needed - the GPU never runs two frames together; only the
HOST-written per-frame state is ringed (SplatPass/PostPass/SvoPass descriptor
sets and UBOs). Same-binary A/B: 17 % wall drop, ~22 ms/frame.
See [[concepts/frame-slot-overlap]] for the design, evidence and the
`VF_TEST_CAM_SPIN` / `VF_TEST_SERIAL_SUBMIT` verification hooks.

## Verifying

Turn quickly left/right in the game: the band must be gone. For an automated
gate, render a rotating camera sequence and compare each frame against the
same camera rendered after a device wait — the two must be identical.
