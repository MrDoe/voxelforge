# Tooling and command-line reference

This page lists everything you can run: the editor's command-line flags and
environment variables, the helper programs, the animation studio, the
`start.sh` launcher, the build targets and the C++ language-server setup.

## `voxelforge`

Flags are parsed in `src/app/cli/args.cpp`. The window is 1600 × 900 by
default.

### Flags

| Flag | Effect |
|---|---|
| `--selftest` | headless acceptance: render 30 frames, assert geometry coverage 3–97 % and blue sky probe; exit 0/1 |
| `--smoke N` | run N frames headless (default 240), report avg/min/max ms |
| `--shot FILE.ppm` | render one deterministic frame (frame 3, no TAA) and exit |
| `--cam X Y Z TX TY TZ` | camera position + look-at target (all 6 required) |
| `--sun ELEV AZIM` | sun direction in degrees (elevation, azimuth) |
| `--animtime S` | fix the water/grass animation clock for reproducible shots |
| `--mode splat\|svo` | render backend: Gaussian surfels (default) or the SVO reference raymarcher; `F` toggles it live |
| `--probe X Y Z` | print field signed distance + material at a point and **exit before Vulkan init** — works without a GPU/window; reads the live layered world incl. ai_edits |
| `--width N` / `--height N` | resolution for headless modes (offscreen render target) |
| `--llm-url URL` / `--ollama-url URL` | chat backend override |
| `--llm-model M` / `--ollama-model M` | chat model override |
| `--game` | play the scenery's `game.json` in first person instead of editing ([Game mode](game.md)) |
| `--new-game` | set the current save slot aside and start over (implies `--game`) |
| `--windowed` | keep the game in a window; it otherwise opens in fullscreen. `--width` / `--height` imply it |


Without `--cam`, the camera starts from the scenery's saved `ui` camera, or
from a built-in view over the pond toward the cabin.

### Environment variables

**Everyday:**

| Variable | Effect |
|---|---|
| `VF_LLM_URL`, `VF_LLM_MODEL` | chat backend (override the flags) |
| `VF_PRESENT=immediate\|mailbox` | present mode. Default IMMEDIATE — MAILBOX deadlocks on NVIDIA+X11. |
| `VF_TRACE=1` | per-frame submit/acquire traces + `layered_world` SVO buffer hash logs (determinism checks) |
| `VF_HUD_SHOT=FRAMES:PATH` | after N *presented* frames, copy the composed swapchain frame (HUD included) to PATH and exit — interactive UI screenshots |
| `VF_TEST_PANEL=edit\|world\|render\|textures\|mesh\|ai` | open the sidebar on that section at startup. The sidebar is drawn by the interactive path only, so this is the only way to reach a non-default section from a script — combine it with `VF_HUD_SHOT` to capture a panel. |
| `VF_GUI_TEST=LAYERNAME` | test hook: toggle that layer like its checkbox at frame 20 |
| `VF_TEST_SELECT=x,y,z` | deterministic anchor selection for highlight shots |
| `VF_TEST_HOVER=x,y,z` | deterministic hover highlight |
| `VF_TEST_BRUSH=x,y,z,carve\|add\|delete\|paint\|smooth` | activate the edit tool at a voxel and render only the hover preview (no edit). Brush size via `VF_EDIT_DIAM`/`VF_EDIT_DEPTH`; Smooth strength via `VF_SMOOTH_STRENGTH` |
| `VF_NO_OVERLAY=1` | ignore a saved `assets/runtime_edits.vxw` live-edit overlay at startup (the test scripts set it so interactive painting cannot pollute reference shots) |
| `VF_TEST_EDIT=x,y,z,carve\|add\|delete\|paint\|smooth` | apply one live store brush stamp after load (all modes patch the store, the surfels, the SVO pool and the edited height-texture columns) |
| `VF_TEST_STROKE=x,y,z,steps[,mode]` | simulate a drag stroke; add `VF_TEST_STROKE_SAVE=1` to persist the overlay |
| `VF_TEST_UNDO=1` | close the pending stroke and undo it (undo path check) |
| `VF_TEST_CLEAR=1` | drop every runtime edit + the overlay (the "Clear live edits" button) |
| `VF_OVERLAY_PATH=<file>` | read/write the live-edit store overlay there instead of `assets/runtime_edits.vxw` (tests keep their edits out of the repo assets) |
| `VF_EDIT_DIAM`, `VF_EDIT_DEPTH` | brush width/depth in metres, **snapped to whole voxels** (`App::quantiseBrush`), so `VF_EDIT_DIAM=0.1` is exactly 1 voxel = the per-voxel mode, where Add/Carve stamp a single cell (`EditableWorld::makeSingleVoxel`) instead of a volume |
| `VF_SMOOTH_STRENGTH`, `VF_EDIT_STRENGTH` | terrain Smooth relaxation strength, clamped to 0..1 (the latter is an alias) |
| `VF_LIVE_NOSPLAT=1`, `VF_LIVE_NOSVO=1` | skip one backend when patching a live edit |
| `VF_SPLAT_NOWATER=1` | skip the splat water-plane draw (A/B for the tests: a dug pit stays dry-looking) |
| `VF_SPLAT_DEBUG=15` | splat debug view: magenta = surfel centre inside the edit-brush volume |
| `VF_IMGUI_DEBUG=1` | dump ImGui draw-data stats at frame 5 |
| `VF_SAVE_DIR=<dir>` | game saves and settings go there instead of `scenery/<name>/saves/` |
| `VF_GAME_SCRIPT=<file>` | drive the game from a script at a fixed 60 Hz (commands: `src/app/game/game_script.cpp`) |
| `VF_AUDIO_VOLUME=0..1`, `VF_NO_AUDIO=1` | game sound volume, or no sound |
| `VF_AUDIO_RECORD=<file>` | a run without a sound device writes its mix there (raw float stereo, 44.1 kHz) |


**Scripted UI and screenshots:**

| Variable | Effect |
|---|---|
| `VF_HUD_SHOT=FRAMES:PATH` | after N presented frames, save the whole window (sidebar included) to PATH and exit |
| `VF_TEST_PANEL=edit\|world\|render\|textures\|mesh\|ai` | open the sidebar on that section; combine with `VF_HUD_SHOT` to capture a panel |
| `VF_TEST_SELECT=x,y,z`, `VF_TEST_HOVER=x,y,z` | fix the selected / hovered voxel |
| `VF_GUI_TEST=LAYERNAME` | toggle that layer's checkbox at frame 20 |

**Simulated edits (used by the tests):**

| Variable | Effect |
|---|---|
| `VF_TEST_BRUSH=x,y,z,mode` | arm the brush at a voxel and render only its hover preview (no edit) |
| `VF_TEST_EDIT=x,y,z,mode` | apply one brush stamp after loading (`carve`, `add`, `delete`, `paint`, `smooth`) |
| `VF_TEST_STROKE=x,y,z,steps[,mode]` | simulate a drag stroke; add `VF_TEST_STROKE_SAVE=1` to save it |
| `VF_TEST_UNDO=1` | undo the stroke just made |
| `VF_TEST_CLEAR=1` | clear all live edits (the old overlay is moved to `runtime_edits.vxw.cleared-<timestamp>`) |
| `VF_EDIT_DIAM`, `VF_EDIT_DEPTH` | brush width and depth in metres, snapped to whole voxels. `0.1` is exactly one voxel, which switches Add/Carve to single-cell mode |
| `VF_SMOOTH_STRENGTH` (alias `VF_EDIT_STRENGTH`) | Smooth strength, 0–1 |
| `VF_TEST_MESH_IMPORT='file,name,x,y,z,fit[,mat,yaw,solid]'` | run the Mesh section's import headlessly |
| `VF_TEST_BONE_DRAG="bone:yaw\|pitch\|roll:dx,dy"` | drive the studio's bone-ring drag headlessly |

**Debugging:**

| Variable | Effect |
|---|---|
| `VF_TRACE=1` | per-frame submit/acquire logs and SVO buffer hashes (determinism checks) |
| `VF_LIVE_NOSPLAT=1`, `VF_LIVE_NOSVO=1` | skip patching one renderer after a live edit |
| `VF_SPLAT_NOWATER=1` | don't draw the water plane in splat mode |
| `VF_SPLAT_DEBUG=N` | splat debug views (15: surfels inside the brush in magenta; 16: layer ownership) |
| `VF_IMGUI_DEBUG=1` | dump ImGui draw statistics at frame 5 |

Rendering and effect knobs (`VF_SSAO_*`, `VF_LOD`, …) are listed in
[Rendering](rendering.md) and the [renderer comparison](rendering-comparison.md#tuning-knobs-splat-path).
`AGENTS.md` has the complete list of test hooks.

### Viewing PPM output

`--shot` writes a binary `P6` PPM of the rendered image (no sidebar). To look
at one in a terminal:

```sh
python3 .opencode/skills/voxel-object/scripts/ascii_view.py out.ppm 96 40
```

## Helper programs

Build any of them with `ninja -C build <name>`. All of them read the active
scenery.

### `vf_mcp`: the MCP server

The tool server for AI agents. See [AI editing](ai-editing.md).

### `vf_slice`: ASCII cross-sections

Prints a slice through the merged world (terrain, objects, AI edits) as text.
It needs no GPU and no window, which makes it the quickest way to check an
authored object.

```
vf_slice --axis x|y|z --center X Y Z --span S [--res N] [--band B]
```

- `--axis` is the slice plane's normal, through `--center`.
- Solid cells print their material character; air within `--band` (default
  0.15 m) of a surface prints `+`; open air prints a space.
- Defaults: span 12 m, resolution 61 (allowed range 8–240).

### STL / OBJ mesh import

In the app, use the **Mesh** section (`Ctrl+5`). It lists `.stl` and `.obj`
files under `assets/models/`, or takes a typed path, and writes a named
`.vxw` layer. Options: fit to a size or set an explicit scale, fix the source
axis and winding, pick a material, choose solid or shell, and set the anchor
(from your `Ctrl`-click selection, or from an existing layer's pivot).
Re-importing over an existing layer keeps its position and rotation in
`world.json`.

For reproducible builds, use the command-line converter:

```sh
./build/vf_mesh2vox assets/models/Forrest_Hunting_Cabin.stl \
  --out hamlet_cabin --fit 5 --cell 428,507,676 --mat 6
```

- `--dry-run` prints triangle, bounding-box and grid statistics without
  writing.
- `--fit M` scales the longest side to M metres; `--scale` is for CAD units
  (millimetres: `0.001`).
- The default is a solid fill. Use `--shell` only for a watertight mesh with
  an interior you want to keep hollow; the interior must connect to the
  outside (an open door, for example), or loading fills it solid.
- Placement: `--cell X,Y,Z` (lattice), `--at X,Y,Z` (metres) or
  `--ground X,Z` (on the terrain). Orientation: `--rot-y DEG`, `--swap-yz`
  for Z-up models, `--flip` for inside-out meshes. `--mat N` sets the
  material.

### `heightmap_gen`: the terrain baker

Bakes LakesideHamlet's terrain. Run it only through the build target:

```sh
ninja -C build world
```

It writes `heightmap.png` (2048², 16-bit), `landscape.vxw` (the terrain
surface: cells within ±3 rows of the ground) and `world.json` into
`scenery/LakesideHamlet/`. Existing manifest entries whose files still exist
are kept, including `ai_edits`. Object layers are authored data; the baker
doesn't generate them. The height function is `terrainHeightAt()` in
`tools/heightmap_gen.cpp`: ridged hills around a winding river.

LighthouseIsle has its own baker: `./scenery/LighthouseIsle/bake.sh` (see
[LighthouseIsle](lighthouse_isle.md#re-baking)).

### Other tools

| Program / script | Purpose |
|---|---|
| `vf_trees` | generate tree layers |
| `vf_microvox`, `vf_micro_skin`, `vf_micro_mesh_check` | build micro objects, their skinning and mesh checks |
| `tools/make_sounds.py --source DIR [--music-source DIR]` | build a game's effects (mono FLAC) and music (MP3) from downloaded files; the needed files are listed at the top of the script. Needs ffmpeg |
| `tools/make_voices.py` | speak `audio/lines.json` with CosyVoice; model and reference clips are given as arguments (`--help`). Needs ffmpeg |
| `tools/isle_building_textures.py` | the house and barn textures from CC0 ambientCG photos (downloaded once) |
| `tools/isle_buildings.py` | sort the house and barn shells into parts with their own materials, build the upper house and its stair, clear trees from the walls |
| `tools/isle_lanterns.py` | turn the small voxel wall lamps into lanterns |
| `tools/isle_micro.py [NAME ...]` | the island's own micro objects (animals, wind wheel, cog, note, lanterns) |
| `tools/build_sophia_mouth.sh [wet|dry]` | rebuild Sophia's GLBs; dry builds colour hair from the studio stills and keep the scan ears |
| `tools/sophia_face/{hair_photo,compare_look,turntable_fit}.py` | Sophia hair look-dev: 4×32 strand strips + root/tip colour, measured still comparisons, rotated-GIF per-frame face registration (needs the `sophia-fit` venv) |
| `tools/*.py` | texture fetching and preparation (`check_texture.py`, `prepare_texture.py`), scripted scenery content, diagnostics |

## Animation studio (`--anim`)

```sh
./animation_editor.sh                               # or:
./build/voxelforge --anim --anim-layer micro/alpaca.vxw
```

The studio opens in the sidebar's **Animate** section (`Ctrl+7`) and works on
one micro object. With `--anim`, the animal stops walking around so you can
pose it.

- **Playback:** play, pause, stop, step, a time slider and speed. Clips are
  `.anim` JSON files next to the layer whose `layer` field matches.
  `--anim-time S` pins the time, which makes a `--shot` of the studio
  reproducible.
- **Clips and keys:** *New clip*, *Add body key*, *Add bone key*, *Save
  clip*. If no clip exists, the first edit creates one named `studio`.
- **Posing:** pick a bone in the **Skeleton** list. Three rings appear at its
  joint, one per local axis. Drag a ring to rotate the bone around that axis.
  The rotation is stored as a keyframe at the current time, snapped to the
  clip's frame rate. The first edit at a new time starts from the pose that is
  already showing, so the bone doesn't jump.
- **Pose readout:** the numbers show the pose at the current time,
  interpolated between keys, and editing them sets a key. **Ease out** (Step /
  Linear / Smooth) shapes the curve that starts at a key.
- **Fixing the rig:** each bone has an influence radius (which voxels it
  moves), a length (moves the tip) and a joint position (drag the ring's centre
  dot or type it; the tip stays put, so length and direction change). A
  parent's tip follows a moved child joint, so chains stay connected. *Save
  rig* writes `micro/<name>.rig.json`; *Reload rig* derives it from the voxels
  again.

- **Lamps:** the **Lights** group places up to three directional lamps
  (azimuth 0 = in front of the figure, + toward its left; elevation, strength,
  colour) and an even light from everywhere. *Save lights* writes
  `micro/<name>.lights`, read at the next start; `--anim-lights FILE` names
  another one. A `sun ELEV AZIM` line there places the sun (`--sun` wins).
- **Reference picture:** the **Reference** group compares the model and its
  textures with a photograph (`--anim-ref IMAGE`, any PNG/JPG) using the camera
  fit JSON of the fitting pipeline (`--anim-ref-cams FILE`; the default is
  `tools/sophia_face/fit.json` when present):
  `{"cameras": {"front": [az, el, roll, dist, tx, ty, tz, f], ...}}` in the
  model's source frame (x ahead, y left, z up, metres; the glTF stores
  (x, z, -y)), focal `f` in pixels for an 864 x 1152 frame. Picking a camera
  (`--anim-ref-cam front|left|right|short`) sets the studio view to that
  camera with its own vertical field of view and roll (the engine's 60-degree
  lens is overridden while the reference view is active) and locks it on the
  target's current placement and behaviour transform; the model is projected
  from its REST vertices, so pose and placement cannot move the comparison.
  - **Compare modes** (`--anim-ref-mode overlay|diff|wipe|match`): `overlay`
    blends the picture over the render at `--anim-ref-alpha`; `diff` shows
    `|render - picture| * gain` (`--anim-ref-gain`); `wipe` shows the render
    left of `--anim-ref-wipe` and the picture right of it; `match` copies the
    finished reference photo over the G-buffer subject mask after tonemap
    (exact display sRGB inside the silhouette, backdrop untouched). The
    comparison is a compute dispatch over the finished LDR studio frame
    (`StudioRefPass`, `shaders/studio_ref.comp`) and is pixel-exact when the
    render has the picture's aspect (e.g. `--width 864 --height 1152`):
    picture pixel i lands on render pixel i.
  - **Photo on mesh** (`--anim-ref-mix 0..1`): projects the picture onto the
    rest surface from the fitted camera (`glb_mesh.vert/.frag`, the projection
    rows ride the micro world table); the mix replaces the albedo by 1.
  - **Close-up crop** (`--anim-ref-scale S`, `--anim-ref-off X Y`): a picture
    cut out of the 864 x 1152 frame maps frame pixel = picture pixel * S +
    offset (the dry/wet close-ups).
  - **Region** (`--anim-ref-region X0 Y0 X1 Y1`, picture pixels): compare
    only inside that part of the picture. A target picture pasted into a
    wider frame (the studio targets sit in the 864 x 1152 frame at 96,101,
    672 x 950) shows the overlay/diff/wipe only over its own crop; pixels
    outside keep the render and control-point handles outside are hidden.
    All zero = the whole picture. Panel: the Reference group's **Region**
    field.
  - **Control points:** with **Control points** on, the `fit.json` `"points"`
    (3D targets in the source frame) and the selected view's
    `views.json` `"outline"` (frame pixels) are drawn in the reference view;
    drag a handle to move one. **Save points** writes the edited numbers back
    to those files (nothing is written automatically; the Blender build's
    `project.Warp` bends the head onto them). Only unchanged numbers are kept
    byte-for-byte; other keys and views are left untouched.
  - **Save:** `--anim-ref-out FILE.png` (a headless shot; `--shot` accepts
    `.png` as well) or the panel's **Save PNG** button (reads the finished
    studio frame between frames).
  - Headless hooks: `VF_TEST_REF_DRAG="kind:index:dx:dy"` simulates a
    control-point drag in frame pixels (kind 1 fit point, 2 outline),
    `VF_TEST_REF_SAVE=1` saves after startup, `VF_TEST_REF_POINTS=1` shows the
    handles. Point `--anim-ref-cams` at a scratch copy when testing Save.

Bones form a chain: each bone's rotation is relative to its parent. The studio
only ever writes local rotations. `sampleTrackEuler` in `micro_clip.cpp` is
the single implementation of "bone pose at time t", used both for playback and
for the readout, so they can't disagree.

## `start.sh`

A one-shot launcher. It builds if needed, makes sure a `llama.cpp` server is
running (reusing an existing one rather than starting a second), sets
`VF_LLM_URL` / `VF_LLM_MODEL` to it, and starts `voxelforge` with any
arguments you pass. It refuses to run without baked terrain.

Those variables only feed the legacy direct-LLM client. **The AI panel uses
OpenCode** (see [AI editing](ai-editing.md#setup)), so if you only want the
editor, run `./build/voxelforge` directly.

| Variable | Default | Meaning |
|---|---|---|
| `LLAMA_BIN` | `/opt/llama.cpp/build/bin/llama-server` (fallback `/usr/local/bin`) | server binary |
| `LLAMA_HOST` / `LLAMA_PORT` | `127.0.0.1` / `8080` | address; 8080 and 8088 are also probed |
| `LLAMA_CTX` | `8192` | context size (lower it if VRAM runs out) |
| `LLAMA_NGL` | `99` | layers offloaded to the GPU |
| `LLAMA_MODELS_MAX` | `1` | models kept loaded |
| `LLAMA_SPEC` | `0` | `1` enables speculative decoding |
| `MODELS_INI` | `~/models/models.ini` | model preset file |
| `VF_LLM_MODEL` / `LLM_MODEL` | `gemma-4-e4b` | requested model |

Behavior highlights:

- **Never starts a second llama-server**: probes candidate ports, then checks
  the process table (`pgrep`), extracts ports from `/proc` cmdlines, and
  serializes concurrent launches with an flock. If a process exists but no
  endpoint responds, it aborts with diagnostics instead of double-spawning.
- Model selection avoids OOM swaps: prefers an already-loaded model over the
  requested one when VRAM is occupied.
- Refuses to run without baked assets.
- Exports `VF_LLM_URL=http://$LLAMA_HOST:$LLAMA_PORT/v1` + chosen model and
  execs `voxelforge "$@"`.

To skip llama entirely, launch the binary yourself against Ollama or any
OpenAI endpoint (see [getting started](getting-started.md#ai-editing-quick-start)).

## `play.sh`

Starts the game: configures and builds `voxelforge` and the shaders if needed,
then runs `--game` on LighthouseIsle (`VF_SCENERY_GAME` picks another scenery
with a `game.json`). Extra arguments are passed on, e.g. `--new-game` or
`--windowed`.

## Build targets cheat sheet


```sh
cmake -S . -B build -G Ninja     # configure once
ninja -C build                   # all programs + shaders
ninja -C build world             # bake LakesideHamlet terrain (explicit only)
ninja -C build test-<group>      # run one test group (see Testing)
./build/vf_tests --test-case='*world*'   # run matching unit tests while iterating
```

- Source files are listed explicitly in `CMakeLists.txt`. A new `.cpp` file
  is invisible to the build (and to clangd) until you add it there.
- If `ninja` says "no work to do" after an edit, `touch` the file.
- **Never run `ninja clean` or `ninja -t clean`.** The baked
  `scenery/LakesideHamlet/heightmap.png`, `world.json` and `landscape.vxw` are
  build outputs *and* tracked files, so a clean deletes them. Restore them
  with `git checkout -- scenery/`.

Other build trees in use: `build-dbg`, `build-asan`. No Vulkan validation
layers are installed on the dev machine; the test gates and `VF_TRACE` are the
correctness checks.

## C++ language server (clangd)

clangd works without extra setup once `build/` has been configured:

| Piece | Where |
|---|---|
| server command | `.opencode/opencode.json` → `lsp.clangd` |
| project config | `.clangd` (points at `build/`, sets the clang-tidy checks) |
| compile database | `build/compile_commands.json` (`CMAKE_EXPORT_COMPILE_COMMANDS ON`) |
| fallback symlink | `compile_commands.json` → `build/compile_commands.json` (not in git) |

- clang-tidy checks run only if `clang-tidy` is installed next to clangd
  (for example `clangd-18` plus `clang-tidy-18`). clangd doesn't report a
  missing clang-tidy; the checks just don't run.
- `.clangd` turns off some `readability*` rules on purpose (short names like
  `lx`, `f` suffixes, numeric constants, C arrays in Vulkan push blocks).
- If a diagnostic looks wrong on code that compiles, the database is
  probably stale. **The compiler is the authority:** run `ninja -C build`.

More detail: [`.opencode/wiki/concepts/clang-lsp-setup.md`](../.opencode/wiki/concepts/clang-lsp-setup.md).

## The studio's stage

The studio loads its animal alone (`--anim-world` keeps the world) on a
chequered floor (25 cm squares), so a hoof that slides is seen to slide. The
sidebar picks the animal, its action (stand, walk, graze, run), play / pause /
step, the time scale and the view; clips and bones are in closed groups below.
While no clip plays, the dock shows the **footfalls**: which hoof is down over
the last 8 s, in a horse's walking order, so a correct walk is a staircase.

`tools/walk_gif.py micro/isle_sheep_1.glb out.gif` records the gait as an
animated GIF with that diagram under it.
