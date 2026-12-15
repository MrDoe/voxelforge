---
title: Studio reference compare (photo, projection, control points)
tags: [studio, animation-editor, reference, sophia, projection, compare]
sourceRefs: [src/app/world/studio_reference.cpp, src/render/studio_ref_pass.cpp, shaders/studio_ref.comp, shaders/glb_mesh.frag, docs/tooling.md]
lastReviewed: 2026-12-15
---

# Studio reference compare

The animation studio (`--anim`) can compare the target model and its texture
with a reference photograph, project that picture onto the mesh, and drag the
fitting pipeline's control points. Built 2026-12-14/15 for the Sophia photo
match; Claude owns the fitting pipeline (`tools/sophia_face/`), the editor
reads it and only writes back through the **Save points** button.

## Reference camera and view

`tools/sophia_face/fit.json` holds camera fits in the model's **source
frame** (x ahead, y left, z up, metres; the glTF stores `(x, z, -y)`) for an
864 x 1152 frame: `{"cameras": {"front": [az, el, roll, dist, tx, ty, tz, f]}}`.
`studio_reference.cpp` composes the fit basis with the inverse of the GLB load
transform (`GlbActor.fileTurn`, `origin`, scale, layer offset — stored per
micro world as `m_microSourceFromRest` in `micro_load.cpp`) so the camera and
the projection live in the **REST** frame: pose, freeze and placement do not
move them. Picking a camera sets the studio view to the fitted camera with its
own lens (vertical `tan(half fov) = 576 / f`, overriding the engine's 60°) and
roll (`Camera::roll`; `viewTanHalfFov()` in the frame recorders) and locks it
on the target's current behaviour transform (`renderRot`/`renderOffset`/
`pivot`).

Measured on the shipped Sophia GLB: registering the 864x1152 front render
against `front.jpg` gives scale 0.996, turn 0.000 deg, shift 0.30/0.00 px —
i.e. identity within noise (the residual correlation ~0.64 is model/lighting
difference, not alignment).

## Compare pass (overlay / diff / wipe)

`StudioRefPass` (`src/render/studio_ref_pass.cpp`, `shaders/studio_ref.comp`)
is a compute dispatch after the post pass in `recordStudioFrame`, studio only:
mode 1 overlay (alpha), mode 2 `|render - picture| * gain`, mode 3 wipe (render
left of the split, picture right). The picture maps to the render by
`picture = screen * sc + ofs` where `sc = 2 f tanHalfY / (H * cropScale)`:
at the picture's aspect (864x1152) the mapping is exactly 1:1, and a close-up
crop (`cropScale`, `cropOffset`) maps through the full frame. Pixels outside
the picture keep the render. `region` (picture pixels x0,y0,x1,y1, zero = all)
restricts the compare to that sub-rect: the studio targets are pasted into the
864x1152 frame at 96,101 (672x950), so the overlay/diff/wipe only covers the
crop there (pixels outside stay the render; control-point handles outside are
hidden and not draggable). It is dispatched only when a mode and a fitted
camera are active.

## Photo on the mesh

`glb_mesh.vert` computes homogeneous picture coordinates from `aPos` (the
untouched REST vertex) through three rows pushed in the micro world table
(`MicroWorld.refRow0..2`, `refInfo = (mix, rest camera xyz)`; CPU:
`MicroWorldRow` in `micro_svo_pass.cpp`). `glb_mesh.frag` samples the
reference picture from set 2 (`uRef`, 1x1 dummy when none), decodes sRGB to
linear, fades where the surface turns away from the reference camera, and
mixes into the albedo by the mix slider. Because it is rest-space, the picture
follows the skin when the mesh is posed.

## Control points (the deform workflow)

`fit.json "points"` (24 named 3D targets in the source frame) are projected
through the fitted camera and drawn as yellow handles; the selected view's
`views.json "<view>.outline"` (2D frame pixels, side `L`/`R`) as squares.
Dragging a fit point moves it in the camera-facing plane at its depth;
dragging an outline point moves its frame pixel. **Save points** parses the
JSON into a small DOM that preserves the literal text of every untouched
number (only edited numbers are rewritten), replaces/creates numbers atomically
(temp+rename), and writes `fit.json` and `views.json` — the Blender build's
`project.Warp` bends the head onto those targets next rebuild. Nothing is
written automatically.

## Flags and hooks

`--anim-ref IMAGE`, `--anim-ref-cams FILE` (default
`tools/sophia_face/fit.json`), `--anim-ref-cam NAME|none`, `--anim-ref-mode
off|overlay|diff|wipe`, `--anim-ref-alpha/-wipe/-mix/-gain/-scale`,
`--anim-ref-off X Y`, `--anim-ref-region X0 Y0 X1 Y1` (picture pixels),
`--anim-ref-out FILE.png` (acts as `--shot`; `--shot`
also accepts `.png`). Headless hooks: `VF_TEST_REF_DRAG="kind:index:dx:dy"`,
`VF_TEST_REF_SAVE=1`, `VF_TEST_REF_POINTS=1`. Panel: sidebar **Reference**
group (picture, cameras JSON, camera combo, compare modes, opacity/wipe/gain,
photo-on-mesh mix, crop scale/offset, region, Save PNG, Control points +
Save/Reload).
