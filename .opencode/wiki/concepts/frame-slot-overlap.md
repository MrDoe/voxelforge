---
title: Frame-slot overlap — submit-time fence wait + host-state rings
tags: [rendering, vulkan, frames-in-flight, synchronization, performance]
sourceRefs: [src/app/frame/record_headless.cpp, src/app/frame/run.cpp, src/render/splat_pass.hpp, src/render/post_pass.hpp, src/render/svo_pass.hpp, src/render/set_ring.hpp]
lastReviewed: 2026-12-12
---

# Frame-slot overlap

The frame loop keeps `kMaxFramesInFlight = 3` slots of fences, command buffers and
profiler queries, but the GPU-side images (depth, Hi-Z, G-buffer, HDR, offscreen,
OIT, fur accumulation) are SINGLE-buffered. This is the follow-up the
[[concepts/frame-in-flight-state]] page (the sky-band artifact on turns) left open. The old code therefore waited the
previous frame's fence inside `waitFrameSlot()` before recording the next frame,
which serialized the GPU: frame time was CPU record + GPU time.

The app is CPU-bound (measured on a clean GPU: ~15 ms GPU vs ~37 ms wall per
frame), so the fix is not per-slot images: keep ONE GPU frame in flight and
overlap the CPU recording with the GPU execution instead.

## The change
- The previous-submission fence wait moved from `waitFrameSlot()` to
  `waitPreviousSubmit()`, called immediately before `vkQueueSubmit`
  (`App::m_lastSubmitSlot` tracks the last submitted slot). Frame time becomes
  `max(CPU, GPU)` instead of `CPU + GPU`.
- Every HOST-written per-frame resource is ringed over the slots, because the
  CPU writes frame N+1's copy while the GPU still reads frame N's:
  - `SplatPass`: `m_paramsBuf`, `m_brushBuf`, `m_rotBuf`, `m_occlBuf`,
    `m_planesBuf`, descriptor-set ring (`m_sets`), plus the already-ringed
    selection / indirect draw buffers. `record(..., frameSlot)`.
  - `PostPass`: descriptor-set ring + selection UBO ring.
  - `SvoPass`: descriptor-set ring + selection/brush UBO rings.
  - `vf::SetRing` (`src/render/set_ring.hpp`) is the established pattern for a
    pass that rewrites its bindings every frame.
- The tile path (`VF_TILE`) stays fully serialized: its single set and large
  buffers are out of scope.

## Evidence (same binary, clean GPU, --smoke 240)
- serialized (`VF_TEST_SERIAL_SUBMIT=1`): wall 23.43 s, avg 17.73 ms, geo 17.12
- new: wall 19.45 s, avg 13.26 ms, geo 13.97
- 17 % wall drop; per-frame 104 → 82 ms; the ~22 ms saved is the GPU time now
  overlapped under the CPU.

## Verification hooks
- `VF_TEST_CAM_SPIN=<deg per frame>` turns the headless camera so an A/B has a
  MOVING view; a static shot has identical depth every frame and hides
  cross-frame resource sharing by construction.
- `VF_TEST_SERIAL_SUBMIT=1` drains the queue after every submit and is the
  byte-exact serialized reference to A/B against.

## Follow-ups
- Ring the micro/fur bone-table writes (`MicroSvoPass::m_worldTable`,
  `FurPass::m_table`): a PRE-EXISTING race (they are written before any fence
  wait in both designs), unchanged by this slice.
- The pixel A/B needs the spin hook built and run (moving-camera A/B).
