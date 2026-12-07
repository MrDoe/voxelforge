# Voxelforge

Voxelforge is a 3D world you can fly through and change while it runs. The
terrain is made of voxels, so you can dig, build, smooth and paint it with a
brush and see the result at once. The world around it (buildings, trees, grass,
animals, sea and sky) is drawn on top of that terrain and can be authored
separately. The edits are saved with the world.

A scenery can also be played as a first-person game: see
[Castaway](#castaway-the-game).

![The island seen from the water, with the lighthouse on the left](docs/images/castaway_evening.jpg)

*The editor. The sidebar on the left is the whole interface: Edit, World,
Render, Textures, Mesh, AI and Animate.*

## How it looks

Voxels and surfels are now used mainly for the **terrain**, because that is the
part that has to stay modifiable. The default renderer draws every visible
terrain voxel surface as a small soft disk (a *surfel*), which looks smooth.
Buildings, trees, grass and animals are drawn by their own passes (textured
surfaces, foliage cards, fur). The reference mode traces rays through the raw
voxels, so you see every block of the terrain. Press `F` to switch between
them.

Light is computed in high dynamic range and then tone-mapped. By day the sun
stands out against the sky light, so leaf shadows read clearly on a wall.
Indoors, in the default renderer, the edges of window and lamp shadows are
soft.

| The Render panel at dusk | A pit dug at dusk with the Carve brush |
|---|---|
| ![The Render panel with the sun low over the barn](docs/images/editor_render.jpg) | ![A freshly dug pit in the meadow in low evening light](docs/images/editor_dusk.jpg) |

| The terrain as smooth surfels | The same view as raw voxels |
|---|---|
| ![Meadow, gravel path and barn drawn with the default surfel renderer](docs/images/terrain_surfels.jpg) | ![The same view drawn with the voxel reference renderer: the 10 cm steps of the terrain are visible](docs/images/terrain_voxels.jpg) |

| The LighthouseIsle world | Its animals |
|---|---|
| ![LighthouseIsle seen from the sea: beach, palms, lighthouse, barn and volcano](docs/images/isle_day.jpg) | ![A sheep and a goat in the flowering meadow between the trees](docs/images/castaway_animals.jpg) |

| The windmill and the lighthouse | The room at the top of the barn |
|---|---|
| ![The windmill beside the generator house, the lighthouse behind it](docs/images/isle_windmill.jpg) | ![A small timber room under the roof with a bed, a desk, windows and the stair rail](docs/images/castaway_room.jpg) |

| The barn from the gravel path | The barn's front doors |
|---|---|
| ![The stone and timber barn at the end of the gravel path, with the cottage beside it](docs/images/isle_barn_meadow.jpg) | ![The barn's front wall with a lantern and leaf shadows on the stone](docs/images/castaway_barn.jpg) |

The [renderer comparison](docs/rendering-comparison.md) has close-up crops and
timings for both modes. More screenshots from the work on Castaway, newest first, are
collected on one page: [Castaway Screenshots](https://claude.ai/code/artifact/3f47dad2-926a-4f63-afe9-dde8021451d9).

## Quick start

You need Linux, a GPU with Vulkan 1.3, CMake 3.24 or newer, Ninja, a C++20
compiler, `glslangValidator` and Python 3. CMake downloads all libraries for
you. For 3D audio in the game, also install OpenBLAS and LAPACKE.

```sh
cmake -S . -B build -G Ninja
ninja -C build          # build the programs and shaders
ninja -C build world    # bake the default terrain (needed once)
./build/voxelforge
```

The program opens the world you used last. The first time, that is
**LakesideHamlet**, a village by a lake. To open the island instead:

```sh
./build/voxelforge --scenery LighthouseIsle
```

[Getting started](docs/getting-started.md) covers the first run step by step
and lists fixes for common problems.

## Castaway, the game

Voxelforge runs games that are defined by data in a scenery folder. The first
one, **Castaway**, plays on LighthouseIsle: you wash ashore in the morning and
have to light the lighthouse before a passing ship is gone. How to get there is
yours to find out.

![The island seen from the water, with the lighthouse on the left](docs/images/castaway_evening.jpg)

The game has quiet music, spoken lines, and sounds that come from where things
are: waves, animals, your own steps. With headphones they are placed all around
you ([credits](scenery/LighthouseIsle/audio/CREDITS.md)).

The timber barn has doors that open and close with a sound, and stairs that
lead up to a gallery and a small room under the roof. In **Options → Time** you
can pick any time of day; shadows follow a newly picked time the next time the
game loads.

| The main menu | Picture options |
|---|---|
| ![Castaway's main menu over the island](docs/images/castaway_title.jpg) | ![The Picture page of the options: renderer, resolution, quality and effects](docs/images/castaway_options.jpg) |

```sh
./play.sh               # build if needed, continue or start the game
./play.sh --new-game    # set the current save aside and start over
./play.sh --windowed    # stay in a window (the game opens in fullscreen)
```

| input | action |
|---|---|
| `WASD` or arrows, mouse | walk, look |
| `Shift` / `Space` | run / jump, swim up |
| `E` or `Enter` | pick up, use, open or close a door |
| left mouse button (held) | dig, once you have the tool for it |
| `L` | torch, once you have one |
| `Esc` / `F11` | pause menu / fullscreen |
| `F12` | screenshot, saved in your pictures folder under `Voxelforge` |

An Xbox-style gamepad works too ([the buttons](docs/game.md#playing)).

The main menu also holds the display, rendering and sound options. Saves, options, the
`game.json` format and testing are described in [Game mode](docs/game.md).

### On an Android phone

A phone version of the game, without the editor, is being developed on the
branch `feature/android-port`; it is not part of this branch. Its build steps
and current limits are in `docs/android-port.md` there.

| Options on the phone | Loading |
|---|---|
| ![The options page on a phone, with the resolution slider](docs/images/phone_options.jpg) | ![The loading screen on a phone with a progress bar](docs/images/phone_loading.jpg) |

## Editor controls

| Input | What it does |
|---|---|
| `W` `A` `S` `D`, `Q` / `E` | fly forward/left/back/right, down / up |
| right mouse button + move | look around |
| `Shift` / `Ctrl` (held) | fly faster / slower |
| `Tab` | turn the edit brush on or off |
| left mouse button (brush on) | apply the brush; hold and drag to paint |
| `Ctrl+Z` | undo the last brush stroke |
| `Ctrl` + left click | select a voxel (also the anchor for the AI) |
| `F` | switch renderer: surfels → voxels → 3D Gaussian splats |
| `P` | switch between day and night |
| `Ctrl+1` … `Ctrl+7` | open a sidebar section |
| `Ctrl+B` | collapse the sidebar |
| `O` | open or close the door you are looking at |
| `F12` | screenshot, saved in your pictures folder under `Voxelforge` |

You choose the brush type (Carve, Add, Delete, Paint, Smooth, Rotate, Move) in
the sidebar's **Edit** section. `Esc` does not quit; close the window instead.
[Getting started → Controls](docs/getting-started.md#controls) has the full
list.

## The AI assistant (experimental)

The **AI** section of the sidebar is an experimental side feature, not the
main way to work with Voxelforge. It is a chat: select a spot with `Ctrl` +
left click and type something like "put a small wooden crate here" or "dig a
cave here". The assistant edits the world, and the change shows up in the
window within about a second. **Undo** in the panel restores the files a turn
changed. Live sculpting such as a dug cave is undone with `Ctrl+Z`.

The chat runs through a local [OpenCode](https://opencode.ai) server. The
same editing tools are also available to any other AI agent as an MCP server
(`./build/vf_mcp`). [AI editing](docs/ai-editing.md) explains how to set
both up. Nothing else in the program needs it.

## Documentation

Start at the [documentation index](docs/index.md). It explains the key terms
and suggests what to read for your goal.

| Page | What it covers |
|---|---|
| [`docs/getting-started.md`](docs/getting-started.md) | build, asset bake, controls, headless modes, troubleshooting |
| [`docs/game.md`](docs/game.md) | game mode and Castaway: playing, saves, the `game.json` format, testing |
| [`docs/architecture.md`](docs/architecture.md) | data flow, module tour, synthesis & hot-reload model |
| [`docs/world-format.md`](docs/world-format.md) | VXW binary spec, manifest schema, layer merge rules |
| [`docs/sceneries.md`](docs/sceneries.md) | scenery folders and how to switch between them |
| [`docs/lighthouse_isle.md`](docs/lighthouse_isle.md) | the island scenery: landform, objects, animals, re-baking |
| [`docs/rendering.md`](docs/rendering.md) | GPU contract: handles, brick packing, push block, textures |
| [`docs/rendering-comparison.md`](docs/rendering-comparison.md) | surfels vs SVO side by side: screenshots, zooms, timings |
| [`docs/ai-editing.md`](docs/ai-editing.md) | experimental AI chat backend, tool normalization, MCP protocol reference |
| [`docs/tooling.md`](docs/tooling.md) | full CLI / env reference, baker, `start.sh` |
| [`docs/testing.md`](docs/testing.md) | test gates, suite breakdown, debug workflows |
| [`docs/contributing.md`](docs/contributing.md) | invariants, conventions, gotchas, how-to recipes |


Coding agents should also read [`AGENTS.md`](AGENTS.md).
