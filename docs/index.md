# Voxelforge documentation

Voxelforge is a real-time voxel world editor built on Vulkan 1.3. This page
explains the core ideas in a few minutes, defines the terms the other pages
use, and points you to the right page for what you want to do.

| Smooth surfels (`--mode splat`, the default) | Raw voxels (`--mode svo`, the reference) |
|---|---|
| ![Surfel rendering](images/spo.png) | ![Voxel rendering](images/voxel.png) |

*Same world, same camera. Press `F` in the app to switch.*

## The idea in one minute

1. **A world is a folder of data.** Each world (a *scenery*) lives in
   `scenery/<name>/`. A manifest, `world.json`, lists the layers that make up
   the world: terrain, buildings, trees, the AI's additions, and so on.
2. **Every layer is a list of voxels.** A voxel is a 10 cm cube with a
   colour and a material. Layer files use the `.vxw` format. There is no
   hand-coded geometry anywhere in the program. If something is visible, it
   came from a `.vxw` file.
3. **On load, the layers are merged into one world.** Where two layers claim
   the same voxel, the layer listed first in the manifest wins. The merged
   world is turned into two GPU-friendly forms:
   - **surfels:** one small soft disk per visible voxel face, used by the
     default renderer;
   - **an SVO (sparse voxel octree):** a compact tree of voxel blocks, used
     by the reference ray tracer.
4. **Edits flow back into data.** The brush changes an in-memory voxel store
   and patches only the affected part of the GPU data, so the change shows in
   the same frame. It is saved to `runtime_edits.vxw`. AI edits write layer
   files and the manifest, which the app notices and reloads.

```
scenery/<name>/world.json ─┐
  landscape.vxw            │  merge          ┌─► surfels ─► default renderer ─┐
  house.vxw, trees.vxw …   ├──────► world ───┤                                ├─► screen
  ai_edits.vxw             │                 └─► SVO ─────► reference tracer ─┘
runtime_edits.vxw ─────────┘  (brush edits applied on top)
```

**I want to play the game**

1. [Game mode](game.md) — start Castaway with `./play.sh`; controls, options, saves

## Glossary


| Term | Meaning |
|---|---|
| **voxel / cell** | One 10 cm cube on the world grid. The world is 1024 × 1024 × 1024 cells (102.4 m on each side). |
| **lattice coordinates** | Integer cell indices `[0..1023]` per axis. World coordinates are metres, centred on 0. |
| **scenery** | One complete world in its own folder under `scenery/`. Two ship with the repo: `LakesideHamlet` and `LighthouseIsle`. |
| **layer** | One `.vxw` file listed in `world.json`. It can be enabled, disabled, moved and rotated without touching its voxels. |
| **manifest** | `world.json`: the layer list in priority order, plus textures, sun, and saved UI settings. |
| **record** | One stored voxel in a `.vxw` file: position, colour, material, reflectivity, roughness. |
| **material** | A palette id that sets a voxel's default colour, shininess and texture. |
| **VoxelField** | The merged world, built at load time. Picking, probes and the SVO builder all read it. |
| **ChunkStore (store)** | The editable copy of the world in memory, split into 64³-cell chunks. Brush edits change the store, not the layer files. |
| **overlay** | `runtime_edits.vxw`: the store's edits saved to disk. It is not listed in the manifest and is not tracked by git. |
| **surfel** | A small oriented disk with a soft (Gaussian) edge, one per visible voxel face. Shadows and ambient occlusion are computed on the CPU when surfels are built. |
| **SVO** | Sparse voxel octree. It skips empty space quickly, so the reference renderer can trace rays through it. |
| **brick** | An 8³ block of voxels, the leaf of the SVO. |
| **micro object** | A small, finely detailed object (for example the alpaca) stored as its own voxel world with a finer grid. Micro objects can be rigged and animated. |
| **live edit / store lane** | A brush stroke (or an AI `stamp`/`dig_cave` call) applied to the store. It is instant and undoable, and it is saved in the overlay. |
| **authored edit / data lane** | A change to layer files or `world.json` (for example `write_object`). It is permanent source content and is picked up when the world reloads. |
| **intent** | A request from the MCP server to the running app (in `mcp_intents.jsonl`), used for live edits the app must perform itself. |
| **bake** | An offline step that generates data, for example `ninja -C build world` for the default terrain. It never runs on its own. |

## What to read

**I want to run it and look around.**
[Getting started](getting-started.md), then [Sceneries](sceneries.md).

**I want the AI to build things.**
[AI editing](ai-editing.md).

**I want to compare the renderers.**
[Renderer comparison](rendering-comparison.md).

**I want to change the code.**

1. [Architecture](architecture.md): how the pieces fit together.
2. [Contributing](contributing.md): rules that must not break, conventions,
   step-by-step recipes.
3. [Testing](testing.md): which test group to run for your change.
4. Look up details as needed: [World format](world-format.md),
   [Rendering](rendering.md), [Tooling](tooling.md).

## All pages

| Page | For | Contents |
|---|---|---|
| [`getting-started.md`](getting-started.md) | users, new devs | requirements, build, asset bake, controls, headless modes, troubleshooting |
| [`game.md`](game.md) | players, game authors | `--game`, Castaway, controls, saves, the `game.json` format, scenery lights, wind and moving objects, testing |
| [`castaway_ideas.md`](castaway_ideas.md) | game authors | ideas for Castaway, not designed or built yet |
| [`lighthouse_isle.md`](lighthouse_isle.md) | scenery authors | the LighthouseIsle landform, objects, animals and re-baking |
| [`architecture.md`](architecture.md) | contributors | data flow, per-module responsibilities, synthesis pipeline, hot-reload model, frame loop |
| [`world-format.md`](world-format.md) | contributors | VXW v1 binary spec, `VoxelRecord`, manifest schema, layer merge semantics, `worldfile` API |
| [`rendering.md`](rendering.md) | contributors | descriptor/bindings, `GpuWorld` handle encoding, brick packing, push block, textures, shading overview |
| [`rendering-comparison.md`](rendering-comparison.md) | users, contributors | Gaussian surfels vs SVO: screenshot gallery, pixel zooms, measured timings, when to use which |
| [`ai-editing.md`](ai-editing.md) | users, contributors | chat env vars, tool normalization, `EditableWorld` API, `vf_mcp` JSON-RPC reference |
| [`sceneries.md`](sceneries.md) | users, contributors | scenery folder layout, `assets/` as the shared library, path resolution & selection, what moves on a switch |
| [`tooling.md`](tooling.md) | users, contributors | full CLI/env reference (`voxelforge`, `vf_mcp`, `vf_slice`, `heightmap_gen`), `start.sh` |
| [`testing.md`](testing.md) | contributors | test gates in order, suite breakdown, `visual_check` internals, debugging workflows |
| [`contributing.md`](contributing.md) | contributors | project invariants, code conventions, gotcha catalog, how-to recipes |


## Other sources

- [`AGENTS.md`](../AGENTS.md) at the repo root is the detailed rulebook for
  coding agents. It takes precedence over these pages when they disagree.
- [`history/`](history/) keeps old design plans and logs. They describe
  systems that no longer exist, so don't treat them as a reference for
  current code.
