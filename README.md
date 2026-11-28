# Voxelforge

A real-time voxel world you can fly around, sculpt by hand, or have a local
AI build for you — without touching source code. Everything is data: terrain,
objects, and anything the AI places live in `.vxw` files that hot-reload while
the program runs.

A scenery can also be played as a first-person game: see
[Castaway](#castaway-the-game).

Two renderers ship side by side. The default is a Gaussian-surfel rasterizer
(smooth, fast, the one you'll actually look at); the other is a chunked SVO
sphere tracer kept as the pixel reference. Press `F` to flip between them on
the exact same world.

![The Voxelforge editor: a photo-textured thatched cottage sculpted live in the running world](docs/images/barn1.png)

*The editor in action. The docked sidebar on the left is the whole UI — Edit,
World, Render, Textures, Mesh, AI. Pick a voxel with Ctrl+LMB, ask the chat
for a crate, watch it appear.*

**The same view as raw voxels** (`--mode svo`):

![The barn view rendered with the SVO voxel reference backend](tests/screenshots/barn_svo.png)

## Screenshots

| Night lighting, edited live | Sculpting after dark |
|---|---|
| ![An authored light washing a night scene, adjusted from the Render panel](docs/images/light1.png) | ![Sculpting a burning roof at dusk with the voxel brush](docs/images/light2.png) |

| A cottage | The same cottage as raw voxels |
|---|---|
| ![The thatched cottage from another angle](docs/images/barn2.png) | ![The cottage rendered by the SVO voxel reference backend](tests/screenshots/barn_svo.png) |

| LighthouseIsle scenery | Surfels vs. voxels |
|---|---|
| ![The tropical LighthouseIsle scenery](docs/images/isle_day.png) | ![LighthouseIsle rendered with Gaussian surfels vs. the SVO reference](tests/screenshots/isle_wide.png) |

*Same world, same camera in the last pair — only the geometry backend differs.
See [renderer comparison](docs/rendering-comparison.md) for zooms and timings.*

## Building

```sh
cmake -S . -B build -G Ninja
ninja -C build          # binaries + shaders
ninja -C build world    # bake assets — required once
./build/voxelforge
```

You need Linux with a Vulkan 1.3 GPU, CMake ≥ 3.24, Ninja, a C++20 compiler,
`glslangValidator` and Python 3. Libraries are fetched by CMake, so there is
nothing to install by hand. The asset bake is a separate step on purpose — see
[Getting started](docs/getting-started.md) for requirements, build options and
the one-shot `start.sh` launcher.

## Castaway, the game

Voxelforge runs games that are defined by data in a scenery folder. The first
one, **Castaway**, plays on LighthouseIsle: you wash ashore in the evening and
have to light the lighthouse before a passing ship is gone. How to get there is
yours to find out.

```sh
./play.sh               # build if needed, continue or start the game
./play.sh --new-game    # set the current save aside and start over
./play.sh --windowed    # stay in a window (the game opens in fullscreen)
```

| input | action |
|---|---|
| `WASD` or arrows, mouse | walk, look |
| `Shift` / `Space` | run / jump, swim up |
| `E` or `Enter` | pick up, use |
| left mouse button (held) | dig, once you have the tool for it |
| `L` | torch, once you have one |
| `Esc` / `F11` | pause menu / fullscreen |

The main menu also holds the display options and the choice of renderer
(surfels, voxels, 3DGS). Saves, options, the
`game.json` format and testing are described in [Game mode](docs/game.md).

## Editor controls

| input | action |
|---|---|
| `WASD` / `Q` `E` | move / fly down / up |
| `RMB` + mouse | look |
| wheel | scroll the sidebar |
| `Tab` | arm / disarm the edit brush (also opens the Edit section) |
| `+` / `-` (armed) | brush width ±1 voxel (`Shift` for depth) |
| `Shift+LMB` drag | define a bounding box to scope the brush |
| `X` | clear the bounding box |
| `Ctrl+LMB` | pick a voxel as the anchor for AI builds |
| `F` | cycle renderers: surfels → SVO → 3DGS |
| `B` / `G` / `H` / `J` | texture detail normals / SSR / SSAO / volumetric fog |
| `T` | cycle the AgX tonemap look |
| `Ctrl+B` | collapse the sidebar to the icon rail |
| `Ctrl+1..6` | jump to a sidebar section |
| window close button | quit (`Esc` is reserved and does not exit) |

Edit modes (Carve, Add, Delete, Paint, Smooth, Rotate, Move) are chosen in the
sidebar's Edit section — the letter keys are movement keys, not shortcuts.
Full control reference, including the rotate/move gizmos:
[Getting started → Controls](docs/getting-started.md).

## Editing with AI

The **AI** section of the sidebar talks to any Ollama or OpenAI-compatible
server. Pick an anchor voxel with `Ctrl+LMB` and ask for "a 3×3 wood crate" or
"a small rock" — the tool calls land as `.vxw` changes and show up within
about half a second. A stdio MCP server (`vf_mcp`) exposes the same operations
to external agents.

```sh
VF_LLM_URL=http://127.0.0.1:11434 VF_LLM_MODEL=qwen2.5 ./build/voxelforge
```

See [AI editing](docs/ai-editing.md) for the chat backend, tool normalization
and the MCP protocol reference.

## Documentation

Full developer documentation lives in [`docs/`](docs/index.md):

| doc | contents |
|---|---|
| [`docs/getting-started.md`](docs/getting-started.md) | build, asset bake, controls, headless modes, troubleshooting |
| [`docs/game.md`](docs/game.md) | game mode and Castaway: playing, saves, the `game.json` format, testing |
| [`docs/architecture.md`](docs/architecture.md) | data flow, module tour, synthesis & hot-reload model |
| [`docs/world-format.md`](docs/world-format.md) | VXW binary spec, manifest schema, layer merge rules |
| [`docs/sceneries.md`](docs/sceneries.md) | scenery folders and how to switch between them |
| [`docs/lighthouse_isle.md`](docs/lighthouse_isle.md) | the island scenery: landform, objects, animals, re-baking |
| [`docs/rendering.md`](docs/rendering.md) | GPU contract: handles, brick packing, push block, textures |
| [`docs/rendering-comparison.md`](docs/rendering-comparison.md) | surfels vs SVO side by side: screenshots, zooms, timings |
| [`docs/ai-editing.md`](docs/ai-editing.md) | chat backend, tool normalization, MCP protocol reference |
| [`docs/tooling.md`](docs/tooling.md) | full CLI / env reference, baker, `start.sh` |
| [`docs/testing.md`](docs/testing.md) | test gates, suite breakdown, debug workflows |
| [`docs/contributing.md`](docs/contributing.md) | invariants, conventions, gotchas, how-to recipes |

Engineering conventions for coding agents: [`AGENTS.md`](AGENTS.md).

![Architecture: the LLM writes ai_edits.vxw / world.json, LayeredWorld + VoxelField load them and synthesize the GPU world](docs/1788035427945.png)