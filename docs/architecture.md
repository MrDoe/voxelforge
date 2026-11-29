# Architecture

This page explains how Voxelforge turns voxel files into pixels and how edits
get back into the data. Read it before you change code. The terms used here
(layer, store, surfel, SVO, overlay) are defined in the
[glossary](index.md#glossary).

## The rule everything follows

**Geometry is data.** Every visible surface comes from voxel records in
`.vxw` files: terrain, buildings, trees, AI additions and brush edits. The
renderers and shaders contain no hand-written scene geometry. Something new
appears in the world only when someone writes records, whether a baker, the
brush, the AI tools, the mesh importer or a person editing data.

Two more rules follow from this:

- **Content lives in the scenery, not the code.** Material ids, layer names,
  positions and textures are read from `world.json` and the shared manifests.
  They are never hard-coded in C++ or GLSL.
- **Micro objects are separate.** Small, detailed objects (the alpaca, vases)
  are their own little voxel worlds with a finer grid. They are drawn on top
  of the main world and never merged into it.

## From files to pixels

```
 scenery/<name>/                       load (and reload on change)
 ┌────────────────────┐
 │ world.json         │ ──► LayeredWorld ──► VoxelField ──► per-chunk SVO pools ──┐
 │ landscape.vxw      │     merge enabled     merged world:      (threaded build)   │
 │ <object>.vxw …     │     layers, first     terrain columns +                     │
 │ ai_edits.vxw       │     listed wins       object distance                       │
 └────────────────────┘                       fields                                │
                                                  │                                 │
 runtime_edits.vxw ─────► ChunkStore ◄────────────┘ adopted lazily                  │
   (the overlay)          editable copy, per chunk                                  │
                               │                                                    │
                               ├──► surfelize: one disk per visible face,           │
                               │    shadow + AO baked on the CPU                    │
                               ▼                                                    ▼
                        SplatPass (default)   SvoPass (reference)   3DGS / OIT path
                               └─────────────────┬───────────────────┘
                                                 ▼
                    micro objects ─► fur ─► tone map ─► effects ─► TAA ─► screen
                                            (VF_LINEAR_FX=1: effects before tone map)
```

1. **`LayeredWorld`** reads `world.json`, loads every enabled layer, applies
   each layer's position, rotation and scale, and merges them. When two layers
   claim the same cell, the layer listed first in the manifest wins.
2. **`VoxelField`** is built from the merged records. Terrain becomes one
   column height and material per (x, z). Each object becomes a solid with a
   signed distance field, so its hollow shell reads as filled. Picking,
   `--probe`, the SVO builder and many tests use the field.
3. **SVO synthesis** builds a sparse octree for each 64³-cell chunk in
   parallel. The leaves are 8³ voxel bricks. The pools stay in memory, so a
   later reload rebuilds only the chunks that changed.
4. **`ChunkStore`** is the editable copy of the world. It is created from the
   SVO pools the first time something edits the world. Brush edits change the
   store; the layer files are never touched.
5. **`surfelize`** produces one 80-byte surfel per visible voxel face. Sun
   shadow and ambient occlusion are computed on the CPU at this step. The
   surfels live in a GPU buffer with one slot per chunk, so a single chunk can
   be replaced without touching the rest.
6. **The renderers** draw the same world. `SplatPass` rasterises the surfels
   (default). `SvoPass` ray-traces the octree in a compute shader (reference).
   The 3DGS path draws the surfels as order-independent transparent Gaussians.
   All three write the same HDR colour and G-buffer images, so everything
   after them is shared.

## How changes get in

There are three ways the world changes. Each has its own path.

| Change | Path | Saved to | Undo |
|---|---|---|---|
| **Brush stroke** (or an AI `stamp` / `dig_cave` / `view_click`) | `LiveEditor` edits the store, rebuilds only the touched region, and patches the GPU surfel and SVO buffers in the same frame | `runtime_edits.vxw` (the overlay), written in the background | `Ctrl+Z` |
| **Layer data** (AI `write_object`, mesh import, layer toggles, rotate/move **Apply**) | writes a `.vxw` file or `world.json`; the app polls file size and mtime every ~0.5 s, or reloads at once when it made the change itself | the layer file / `world.json` | AI panel's per-turn Undo; otherwise git |
| **Bake** (`ninja -C build world`, `scenery/*/bake.sh`) | offline programs that regenerate terrain or scripted layers | tracked scenery files | git |

A reload rebuilds only the chunks that changed (the changed layers' bounding
boxes plus a margin). A terrain change, or more than 1024 dirty chunks,
triggers a full rebuild. After the reload, the overlay is applied again on
top, so brush edits survive layer changes.

### Live editing in more detail

- The store keeps each chunk in one of three states: **Empty**, **Solid**
  (uniform underground fill) or **Explicit** (8³ bricks plus solid boxes, in
  the same layout the GPU uses).
- An edit is a list of cell changes (`Set`, `Clear`, `Paint`). Only the
  edited box plus a 12-cell margin is rebuilt, snapped to 8³ blocks. A unit
  test checks that this partial rebuild matches a full chunk rebuild byte for
  byte.
- `LiveEditor` keeps a surfel cache per chunk and re-shades only the cells
  near the brush. `SplatPass::patchChunkSurfels` writes the new run into that
  chunk's slot. If the run no longer fits, the chunk moves to free space and
  the buffer grows if needed. `SvoPass::patchChunk` does the same for the
  octree, so both renderers show the edit in the same frame.
- The terrain height texture is updated for edited columns, so water,
  shadows and foam match the new ground.
- Water is one flat plane at a fixed level (`WATER_LEVEL = -0.9` m). Digging
  below that level fills with water automatically, with no extra bookkeeping.
- Dragging stamps every quarter brush width. A stamp typically costs 5–25 ms.
- `OverlayWriter` saves the edited chunks to `runtime_edits.vxw` when you
  release the mouse. It writes a temporary file and renames it, in the
  background. The overlay isn't listed in `world.json`; the app loads it
  explicitly at startup and after every reload.

## Source tour

### `src/voxel/`: the world

| File | Responsibility |
|---|---|
| `common.hpp` | Constants the whole program depends on (`WORLD = 102.4`, `VOXEL = 0.1`, `CHUNK_N = 64`, `GRID_N = 16`, `BRICK_N = 8`, `WATER_LEVEL = -0.9`), the material palette, deterministic noise, SDF primitives |
| `scenery.{hpp,cpp}` | finds the active scenery folder (`scenery::root()`) |
| `worldfile.{hpp,cpp}` | reads and writes `.vxw` files and `world.json` (see [World format](world-format.md)) |
| `layered_world.{hpp,cpp}` | owns the loaded world: manifest polling, layer merge, threaded SVO synthesis, dirty-chunk tracking |
| `voxel_field.{hpp,cpp}` | the merged world at load time: terrain columns plus object distance fields |
| `chunk_store.{hpp,cpp}`, `chunk_index.hpp` | the editable voxel store and its chunk numbering |
| `live_editor.{hpp,cpp}` | brush stamps over the store, with per-chunk surfel caches |
| `surfelize.{hpp,cpp}` | builds surfels and bakes their shadow and AO |
| `editable_world.{hpp,cpp}` | writes `ai_edits.vxw` (box, cylinder, ellipsoid, stamp, import) |
| `picking.{hpp,cpp}` | mouse ray → voxel, against the field or the store |
| `micro_*.{hpp,cpp}` | micro objects: their own SVO, rig, skinning, animation clips, behaviours, mesh |
| `fur_cards`, `grass_cards`, `irradiance_volume`, `collision` | supporting code for fur and grass cards, a coarse indirect-light volume, and sphere/cylinder collision against the world |

### `src/render/`: GPU passes

| File | Responsibility |
|---|---|
| `render/svo_pass.{hpp,cpp}` | Compute pipeline around `svo_raymarch.comp`; owns the five SSBOs, descriptor set, selection/hover UBO; defines `RaymarchPush` (128 B). |
| `render/taa_pass.{hpp,cpp}` | TAA resolve compute pass (AABB-clamped history blend, no reprojection). Interactive mode only. |
| `render/splat_pass.{hpp,cpp}` | Primary Gaussian-surfel raster backend: sky/opaque/water pipelines, chunk draws, frustum + GPU cull + Hi-Z occlusion. |
| `render/post_pass.{hpp,cpp}` | Deferred post: bloom, AgX tonemap, selection/hover/depth-marker outlines, bounding-box wireframe. |
| `render/ssao_pass.{hpp,cpp}` | Two-band SSAO (raw AO + apply/blur) over the G-buffer. |
| `render/ssr_pass.{hpp,cpp}` | Screen-space reflections. |
| `render/volumetric_fog_pass.{hpp,cpp}` | Volumetric fog march to the G-buffer hit (opt-in). |
| `render/motion_blur_pass.{hpp,cpp}` | Motion blur using previous-frame camera. |
| `render/dof_pass.{hpp,cpp}` | Depth of field (focus distance / focal length). |
| `render/micro_svo_pass.{hpp,cpp}` | Overlay of separate micro-voxel SVO worlds into the main G-buffer, and the RASTER MESH actor path (winding-oriented at load, depth prepass + `EQUAL`). |
| `render/fur_pass.{hpp,cpp}` | Translucent hair-card layer over micro objects, and the ground grass cards with their wind. |
| `render/environment_pass.{hpp,cpp}` | Environment/IBL pass (initialised; not recorded in the current frame loop). |
| `rhi/context.*` | Vulkan instance/device/VMA allocator, queue, `immediateSubmit` helper. |
| `rhi/resources.*` | `Buffer`/`Image3D` factories, staging uploads, 2D readback, `transitionImage` (sync2). Note: some `VkPipelineStageFlags2` values exceed 32 bits — cast carefully. |
| `rhi/swapchain.*` | Swapchain with `PresentPolicy {PreferMailbox, Immediate}`, recreate-on-resize. |

### `src/game/`, `src/audio/` — the game

Library `vf_game`, without GPU or window, unit-tested.

| path | responsibility |
|---|---|
| `game/` | `game.json` loading, the player body and collision, game state and flags, saves, settings, dig planning |
| `audio/` | software mixer (effects, placed sounds, music, speech), file decoding, spatialisers (binaural via SAF, stereo pan), synthesis, miniaudio output |

### `src/app/` — the program


### `src/app/`: the program

- `cli/` — the command line and the `--shotlist` view list (`parseArgs`).
- `rhi/` — window/swapchain bring-up, the offscreen targets and teardown;
  `present_probe.*` is the one place a swapchain `VkResult` is reported.
- `world/` — the layered world: layer list, terrain/objvol uploads, the reload
  path, the runtime-edit overlay, the surfel stream, and `lamps.cpp` (which
  point lights exist, including the micro objects' lamps).
- `textures/` — the material atlas binding table and its hot-swap poll.
- `edit/` — the live-edit brush (stamps, undo, clear) and the object
  rotate/move pose commit, the only writers of `world.json`'s placement.
- `game/` — the binding of `vf_game` to the engine: update, interaction, HUD
  and menus, the test script. With `--game` it runs instead of the camera and
  editor input ([Game mode](game.md)).
- `mesh/` — STL/OBJ import; the GUI section and the headless hook share it.
- `ui/` — the one docked sidebar: chrome, the six sections, the scene
  overlays, and `gizmo_math.*` (the shared projection/hit-test contract).
  `panel_animate.cpp` + `timeline.cpp` are the animation studio's panel, and
  `bone_gizmo.cpp` is its bone posing: the ring geometry (shared by the
  overlay that draws it and the frame loop that hit-tests it), the keyframe
  writer, and the drag law — see [Tooling](tooling.md#animation-studio---anim).
- `frame/` — startup, the frame loop and its slices, the headless and
  interactive recording paths, the photorealism chain, `--selftest`, the GPU
  timestamp profiler. `frame.hpp` holds the per-frame state the slices share.
- `chat_ui.{cpp,hpp}` — ImGui chat window; worker thread for LLM requests,
  tool dispatch into `EditableWorld`, immediate reload trigger, unknown-tool
  self-correction retry.


| Folder | Responsibility |
|---|---|
| `cli/` | command-line parsing |
| `rhi/` | window, swapchain, off-screen images, teardown |
| `world/` | layer list, reloads, terrain uploads, the overlay, the surfel stream |
| `textures/` | material texture binding and hot-swap |
| `edit/` | brush, undo, clear, rotate/move commit, box selection, MCP intents |
| `mesh/` | STL/OBJ import |
| `ui/` | the docked sidebar and its sections; reuse `ui_types.hpp` and `ui_primitives.*` rather than raw ImGui |
| `frame/` | startup, the frame loop, recording, self-test, profiler |
| `chat_ui.cpp` | the AI section (an OpenCode client) |

### `src/ai/` and `tools/`

- `src/ai/mcp_server.cpp` is `vf_mcp`, the MCP server that agents use to
  inspect and edit the world. `opencode_client.*` connects the in-app chat to
  OpenCode. `ollama_client.*`, `tools.hpp` and `system_prompt.hpp` belong to
  an older direct-LLM chat that remains only for tests.
- `tools/heightmap_gen.cpp` bakes the LakesideHamlet terrain;
  `tools/isle_gen.cpp` bakes LighthouseIsle's.
- `tools/scene_slice.cpp` (`vf_slice`) prints ASCII cross-sections of the
  world.
- `tools/mesh_to_voxel.cpp` (`vf_mesh2vox`) converts STL/OBJ files into
  layers. Other `tools/` programs prepare micro objects, textures and scripted
  scenery content (see [Tooling](tooling.md)).

## The frame loop

`src/app/frame/run.cpp` is the only file that knows the order of a frame. The
order of its calls is the contract. For example, input is handled before the
brush preview because the preview uses what input wrote.

```
resize check
poll world + textures (every ~0.5 s; consumes MCP intents)
update micro-object behaviours and animation
process input (camera, picking, brush)  →  update brush preview  →  hotkeys
wait for a free frame slot
record:
  world pass         splats | SVO | 3DGS (+ OIT composite)
  micro objects      overlay into the same G-buffer
  fur cards
  post + effects     exposure → tone map + outlines → SSR, SSAO, fog, motion blur, DoF
                     (VF_LINEAR_FX=1 swaps this: effects on linear HDR, then tone map)
  TAA                interactive only, when enabled
  copy to swapchain
  sidebar / HUD      ImGui inside its own dynamic-rendering pass
present
```

- Two frames are in flight. There is one acquire semaphore per swapchain
  image, which avoids a present deadlock on NVIDIA with X11.
- Headless modes (`--shot`, `--selftest`, `--smoke`) skip TAA, window
  events and presenting. The animation clock only advances in interactive
  mode, so headless frames are reproducible.

## Threads

| Thread | Work |
|---|---|
| main | window, input, Vulkan submission, UI, picking, world polling |
| synthesis workers (one per core) | build chunk octrees during a load or reload; joined before the GPU buffers are swapped |
| overlay writer | saves `runtime_edits.vxw` in the background |
| chat worker | talks to the OpenCode server (HTTP and an event stream) |

The merged world and the field are read-only during synthesis. Each worker
owns its own chunk pools. `world.json` is written only from the main thread,
between frames.
