# Voxelforge documentation

Voxelforge is a real-time dynamic voxel world rendered primarily with Gaussian
surfels rasterized from `.vxw` records, with a chunked sparse-voxel-octree (SVO)
sphere tracer kept as the pixel reference (`--mode svo`). A local LLM edits the
world at runtime through chat or MCP tool calls. Every piece of geometry lives in
plain `.vxw` voxel-record files that are merged, signed-distance-transformed and
synthesized into GPU octrees + surfels on the fly.

| Gaussian surfels (`--mode splat`, default) | SVO raymarcher (`--mode svo`) |
|---|---|
| ![Gaussian-surfel rendering](images/spo.png) | ![SVO voxel rendering](images/voxel.png) |

*Same world, same camera — `F` toggles the backend live. The
[renderer comparison](rendering-comparison.md) has the full screenshot set,
pixel-level zooms and measured timings.*

## Reading paths

**I just want to run it**

1. [Getting started](getting-started.md) — build, bake assets, controls, troubleshooting

**I want to play the game**

1. [Game mode](game.md) — start Castaway with `./play.sh`; controls, options, saves

**I want to drive the world with AI**

1. [AI editing](ai-editing.md) — chat backend config, MCP server protocol and tool reference

**I want to see the renderers compared**

1. [Renderer comparison](rendering-comparison.md) — surfels vs SVO side by side,
   with screenshots, zooms and measured timings

**I want to change the code**

1. [Architecture](architecture.md) — how the pieces fit, module tour, reload model
2. [Contributing](contributing.md) — invariants, conventions, gotchas, recipes
3. [Testing](testing.md) — verification gates and debug workflows
4. Topic references as needed: [World format](world-format.md),
   [Rendering & GPU contract](rendering.md), [Tooling & CLI](tooling.md)

## Document map

| document | audience | contents |
|---|---|---|
| [`getting-started.md`](getting-started.md) | users, new devs | requirements, build, asset bake, controls, headless modes, troubleshooting |
| [`game.md`](game.md) | players, game authors | `--game`, Castaway, controls, saves, the `game.json` format, scenery lights, wind and moving objects, `test-game` |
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

## History

Design history lives under [`history/`](history/) — kept for archaeology, **not**
safe as a reference for current code:

- [`history/rework.md`](history/rework.md) — the records-only architecture plan (executed)
- [`history/ImplementationPlan.md`](history/ImplementationPlan.md) — milestone history & roadmap
- [`history/THREAD_SUMMARY.md`](history/THREAD_SUMMARY.md) — dated design log (pre-rework systems described therein are gone)

`AGENTS.md` at the repo root is the engineering conventions file for coding agents
and stays authoritative for session behavior; these pages carry the deep detail.
