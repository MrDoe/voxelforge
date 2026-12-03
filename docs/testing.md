# Testing

Voxelforge's tests are split into **groups**. You run only the group that
covers what you changed. This page tells you which group to pick, what each
group checks, and what a failure usually means.

## The short version

```sh
ninja -C build                 # build first
ninja -C build test-<group>    # then run the smallest covering group
```

- **Never run bare `ctest`** and don't look for a "run everything" target.
  Every test is gated by `tests/group_gate.py`, so a bare `ctest` skips all
  of them, and there is deliberately no `test-all`.
- Tests that load a world need the baked terrain. After a fresh checkout, run
  `ninja -C build world` once.
- While iterating on unit tests, you can run a filter directly, for example
  `./build/vf_tests --test-case="chunk*"`. That doesn't replace running the
  group.

### Which group do I run?

| You changed… | Run |
|---|---|
| brush hover preview (tint, depth marker) | `test-preview` (the fastest useful gate) |
| `ChunkStore`, stamps, undo, overlay | `test-store`, then `test-live-edit` |
| `surfelize.cpp`, surfel geometry or size | `test-surfel` |
| layer merge, SVO build, `.vxw` reading/writing | `test-world` |
| shaders, camera, scene geometry | `test-visual` |
| app CLI, sidebar logic, gizmos, OpenCode client | `test-app` |
| `vf_mcp` tools or the intent bridge | `test-mcp` |
| micro objects | `test-micro` |
| fur cards | `test-fur` |
| SSAO, SSR, post effects | `test-effects` |
| material textures | `test-textures` |
| volumetric fog | `test-fog` |
| night lighting | `test-night` |
| broad CPU-only change | `test-unit` |
| just want a quick sanity check | `test-smoke` (`test-fast` is an alias) |

Run more than one group only when your change crosses those areas.

> **Known failures:** `test-live-edit` has known-red `object_smooth` and
> `object undo` checks on the shipped LakesideHamlet (see `AGENTS.md`). A
> different number of failures there doesn't mean you fixed something.

## All groups

| Group | Contains |
|---|---|
| `test-unit` | every doctest case in `vf_tests` |
| `test-app` | app-side unit tests (CLI, sidebar, gizmo math, OpenCode client) |
| `test-surfel` | surfel unit tests, the visual check, the GPU self-test |
| `test-store` | store unit tests plus the fast live-edit check |
| `test-world` | world and `.vxw` unit tests |
| `test-mcp` | `mcp_v2_check`, `mcp_selector_check`, `mcp_view_check` |
| `test-live-edit` | store unit tests, the full live-edit check, the box-select check |
| `test-preview` | `live_edit_check.py --only preview` (renders its own baseline) |
| `test-visual` | visual check, G-buffer check, 3DGS check, micro and fur checks, GPU self-test |
| `test-micro` | `micro_check.py` and `fur_check.py` |
| `test-fur` | `fur_check.py` |
| `test-effects` | SSAO check, reflection check |
| `test-textures` | texture check, reflection check |
| `test-fog` | fog check |
| `test-night` | night check (separate thresholds; two extra world loads, so not in smoke) |
| `test-smoke` | the fast variant of each area |

`ctest -N` lists every individual test, but they only run through a group.

## Rules for test runs

- **Protect your edits.** Any run that stamps the world rewrites the active
  scenery's `runtime_edits.vxw` unless `VF_OVERLAY_PATH` points elsewhere.
  The test scripts set it; do the same for your own scratch renders.
- **Restore manifests.** The app rewrites `world.json` from its layer list.
  A test that toggles layers must restore it; check with `git diff scenery/`.
- **Judge images by numbers.** The gates compare pixels. To look at a PPM
  without a viewer:
  `python3 .opencode/skills/voxel-object/scripts/ascii_view.py <ppm> 96 40`.
- Screenshots meant for people go in `tests/screenshots/`. Scratch renders go
  in `/tmp`.
- **Keep it quiet.** A windowed game run opens the sound device (a `--smoke` or
  `--shot` run does not). Set `VF_NO_AUDIO=1` for every scripted launch and
  check sound with the script expectations (`expect voice`, `played`, `music`,
  `loop`, `volume`) or a `VF_AUDIO_RECORD` file.

## What the main gates check

### Unit tests (`vf_tests`, doctest)

| File | Covers |
|---|---|
| `test_store.cpp` | store adoption vs. the field; set/clear/paint; Smooth behaviour; partial rebuild == full rebuild; rebuilt octree validity; overlay save/load round trips |
| `test_world.cpp` | SVO synthesis sparsity and determinism; field vs. expected shapes |
| `test_worldfile.cpp` | `.vxw` v1/v2 round trips; corruption rejection; manifest round trip; placement maths |
| `test_surfelize.cpp` | surfel generation |
| `test_editable.cpp` | `ai_edits` writer: import, dedupe, bounds |
| `test_picking.cpp` | mouse-ray picking and the bottom-centre anchor rule |
| `test_camera.cpp` | camera basis, pitch clamp, movement keys |
| `test_box_select.cpp`, `test_selector.cpp` | box selection and the shared region selector |
| `test_collision.cpp`, `test_micro.cpp` | world collision; micro objects |
| `test_mcp_tools.cpp`, `test_mcp_builders.cpp` | `vf_mcp` tool logic |
| `test_chat_tools.cpp` | fuzzy tool-name matching and tool-call parsing |
| `test_authoring.cpp` | SDF primitives and stamp semantics |
| `test_app_*.cpp` | CLI parsing, sidebar logic, gizmo maths, OpenCode client |

### `visual_check.py`

Renders three fixed views at 480 × 270 and checks each one:

| Shot | Camera |
|---|---|
| hero | `-16 6.5 -14 → 6.5 0.8 11` |
| house | `2.5 1.3 6.0 → 6.8 1.0 12.2` |
| water | `8.5 0.6 8.2 → 4.5 -1.1 6.8` |

- geometry covers **3–98.5 %** of the frame;
- fewer than **5 %** near-black pixels (luma < 30) inside the silhouette,
  which catches objects that render hollow;
- the top eighth of the frame is mostly blue sky.

It also renders layer-ownership debug views while rotating and moving
`hamlet_cabin.vxw` in preview. Only the selected object may change, the
trackball and move handles must hit-test correctly, and `world.json` must be
byte-for-byte unchanged afterwards.

### `--selftest` (GPU self-test)

Renders 30 frames and applies the same coverage and sky checks, then prints
a 3 × 3 grid of average colours to help diagnose a failure.

### `live_edit_check.py`

Renders a close view before and after a live edit (`VF_TEST_EDIT`) and
checks that the change is visible but local (2–70 % of pixels), in both
renderers where relevant:

- **Add, Delete, Paint** each produce a visible change, and an edited chunk
  keeps its fine surface detail;
- **Smooth** on an object logs `smooth object:` and changes a bounded area;
- **hover preview** tints the affected surfels without editing;
- **water:** a hole dug below the water level fills with water that matches
  the river's colour, and a subtractive preview never tints the water;
- **undo and Clear live edits** restore the original frame, and Clear
  removes the overlay file;
- every edited frame still passes the coverage, black-pixel and sky checks.

### Effect gates

- **`ssao_check.py`:** with SSAO on, the sky is unchanged, land darkens by
  0.1–9 %, and the raw AO term is active on solid pixels. It runs both
  renderers on all three views.
- **`reflection_check.py`:** builds a temporary scenery with a glossy floor,
  a glowing panel and a wall. Reflections must appear in the open and be
  blocked behind the wall. Authored point lights must have no effect.
- **`fog_check.py`, `texture_check.py`, `night_check.py`:** fog, material
  textures, and night-time thresholds (the daylight checks would wrongly fail
  a correct night frame).
- **`gbuffer_check.py`:** extra G-buffer outputs carry data but don't change
  the final image.
- **`dgs_check.py`:** the soft-rim renderer (`--mode hybrid`) changes only
  silhouette edge pixels; splat and SVO output stays identical.
- **`micro_check.py`, `fur_check.py`:** micro objects render solid and in the
  right place; fur stays on the object, with a fixed pose and zero noise
  floor.

### `mcp_view_check.py`

Starts a live headless app, calls `dig_cave` and requires an inline report
within five seconds, one undo step and a saved overlay. It then exercises the
other `view_*` tools.

## When a gate fails

Env knobs: `VF_SSAO_STRENGTH` / `VF_SSAO_RADIUS` / `VF_SSAO_BLUR` /
`VF_SSAO_DEBUG` (see `docs/rendering.md`).

## `reflection_check` (`tests/reflection_check.py`)

A hermetic SSR/emission gate. It builds a temporary scenery with a glossy
floor, an emissive textured panel and a two-voxel wall, then renders four
states per backend (`splat` and `svo`): wall absent/present × SSR on/off.
The floor ROI is strictly in front of the wall, so wall-surface SSR cannot
pollute the measurement. The open state must show a visible reflection; the
behind-wall state must reduce its mean contribution to <25% and its changed
pixel share below 1%. The direct emitter must also be occluded by the wall.
The startup log must show the material-15 emissive texture and a derived
light, proving the texture→atlas→emission path fired.

The same gate then adds a 50-intensity authored point light at the camera.
The renderer must report it as ignored and produce a pixel-identical frame
(0.000000 mean, 0.000000% changed). All authoring and overlay writes stay in
the temporary scenery. `test_store` separately pins that an above-water
emissive stamp creates one cluster while an identical submerged stamp creates
none.

**Currently failing:** the night-time SSR sky is now dimmed, and this check's
`project()` is turned 180 degrees, so its "floor" region lies on the hillside
above the panel. It passed on the daytime sky reflected there and now reports
"open emissive reflection is not visible". With the sign corrected the
visibility test passes and the wall-leak limit fails, as it also does without
the dimming; the region and limit still have to be decided.

## Test groups

| Group | Use for | Includes |
|---|---|---|
| `test-unit` | broad CPU/core changes | all doctest cases |
| `test-surfel` | `surfelize.cpp`, surfel/radius/geometry | focused surfel doctests, fast visual/live checks, GPU selftest |
| `test-store` | `ChunkStore`, edits, rebuilds | chunk doctests + fast live edit |
| `test-world` | layered world, SVO, VXW records | world/worldfile doctests |
| `test-live-edit` | brushes, live patches, undo/clear | store doctests + full live-edit check + fast variant |
| `test-preview` | brush hover preview: tint hue, Depth marker, SVO parity | `live_edit_check.py --only preview` (renders its own baseline) |
| `test-visual` | camera, shaders, scene geometry | full visual check + fast variant + GPU selftest |
| `test-fur` | the fur cards over the micro objects | `fur_check.py` (pose PINNED, noise floor must be 0 px, signal, confinement, footprint detail/spread, backend parity, escape hatch) |
| `test-effects` | SSAO/post effects | full SSAO check + fast variant + reflection/occlusion check |
| `test-textures` | atlas/material textures | full texture check + fast variant + emissive reflection check |
| `test-fog` | volumetric fog | full fog check + fast variant |
| `test-game` | game mode (`src/game/`, `src/audio/`, `src/app/game/`, `game.json`, LighthouseIsle) | game unit tests + `game_check.py` (scripted play-through; fails if a scenery file changes) |
| `test-smoke` | quick cross-area sanity | all fast variants; `test-fast` is an alias |

The CTest entries remain individually discoverable with `ctest -N`, but they
are group-gated. A bare `ctest` invocation is intentionally not a release or
iteration command; there is no `test-all` target.

## Fast debug workflows

For quick edit/build iteration, use the short smoke group:

```sh
ninja -C build test-smoke       # `test-fast` is a compatibility alias
```

For a surfel-only change, prefer `ninja -C build test-surfel`; for a live
editing change use `ninja -C build test-live-edit`. The smoke scripts are
selected with `VF_FAST_TESTS=1` internally and never start unrelated full
render matrices.

PPM files can be reviewed without an image viewer via
`.opencode/skills/voxel-object/scripts/ascii_view.py <ppm> COLS ROWS`.
Judge screenshots by pixel evidence only — never by asking a vision model.

## What to do when a gate fails

| Failure | Likely cause |

|---|---|
| "run 'ninja -C build world'" | terrain not baked; run the bake |
| too many black pixels inside the silhouette | objects rendering hollow, or an SVO/brick distance regression; slice the object with `vf_slice` |
| self-test coverage out of range | the camera sees only sky or no terrain: a layer is disabled, or the height map is broken |
| `VF_TRACE` hash changes between runs | something non-deterministic (unordered iteration) entered synthesis |
| the sidebar draws nothing | the dynamic-rendering wrap around ImGui was lost in `frame/record_interactive.cpp` |
| a failing line isn't in your change | stale object file: `touch` the source and rebuild |
