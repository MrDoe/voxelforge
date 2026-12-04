# Voxelforge

Voxelforge is a voxel world you can fly through and edit while it runs. You can
dig, build and paint with a brush, import 3D models, or ask an AI assistant to
build things for you. You never have to touch source code.

Everything in a world is data. Terrain, buildings, trees and whatever the AI
adds are stored as voxel files (`.vxw`) in a folder. The running program
reloads them when they change.

A scenery can also be played as a first-person game: see
[Castaway](#castaway-the-game).

![The Voxelforge editor: a photo-textured thatched cottage sculpted live in the running world](docs/images/barn1.png)

*The editor. The sidebar on the left is the whole interface: Edit, World,
Render, Textures, Mesh, AI and Animate.*

## How it looks

Voxelforge can draw the same world in several ways. The default draws every
voxel surface as a small soft disk (a *surfel*), which looks smooth. Thin
sticks such as posts, rails and braces are the exception: they are drawn as
voxel faces, so they keep their shape. The reference mode traces rays through
the raw voxels, so you see every block. Press `F` to switch between them.

Light is computed in high dynamic range and then tone-mapped. By day the sun
stands out against the sky light, so leaf shadows read clearly on a wall.
Indoors, in the default renderer, the edges of window and lamp shadows are
soft.

| Night lighting | Sculpting after dark |
|---|---|
| ![A night scene, adjusted from the Render panel](docs/images/light1.png) | ![Sculpting a burning roof at dusk with the voxel brush](docs/images/light2.png) |

| A cottage (smooth surfels) | The same cottage as raw voxels |
|---|---|
| ![The thatched cottage](docs/images/barn2.png) | ![The cottage drawn with the voxel reference renderer](tests/screenshots/barn_svo.png) |

| The LighthouseIsle world | Its animals |
|---|---|
| ![LighthouseIsle from the air: beach, jungle, volcano, lighthouse and a ship at sea](docs/images/isle_day.png) | ![Sheep grazing in the tall grass between the trees](docs/images/castaway_animals.png) |

| Thin timber on the windmill | The room at the top of the barn |
|---|---|
| ![The windmill's timber tower with crisp cross braces, the lighthouse behind it](docs/images/isle_windmill.png) | ![A small timber room under the roof with a bed, a chest, windows and the stair, lit by a lantern](docs/images/castaway_room.jpg) |

![The timber barn with both front doors open: weathered boards with leaf shadows, a stair with a railing, lit lanterns and the back door open to the garden](docs/images/castaway_barn.jpg)

*The barn on LighthouseIsle, with its doors held open and the sun as at 15:00.*

The [renderer comparison](docs/rendering-comparison.md) has close-up crops and
timings for both modes.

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
one, **Castaway**, plays on LighthouseIsle: you wash ashore in the evening and
have to light the lighthouse before a passing ship is gone. How to get there is
yours to find out.

![The island in the evening, seen from the sea, with the ship far out](docs/images/castaway_evening.png)

The game has quiet music, spoken lines, and sounds that come from where things
are: waves, animals, your own steps. With headphones they are placed all around
you ([credits](scenery/LighthouseIsle/audio/CREDITS.md)).

The timber barn has doors that open and close with a sound, and stairs that
lead up to a gallery and a small room under the roof. In **Options → Time** you
can pick any time of day; shadows follow a newly picked time the next time the
game loads.

| The main menu | Sound options |
|---|---|
| ![Castaway's main menu over the island](docs/images/castaway_title.png) | ![The Sound page of the options: volumes and 3D audio](docs/images/castaway_options.png) |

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
| `Ctrl` + left click | select a voxel (the AI builds there) |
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

## The AI assistant

The **AI** section of the sidebar is a chat. Select a spot with `Ctrl` + left
click and type something like "put a small wooden crate here" or "dig a cave
here". The assistant edits the world, and the change shows up in the window
within about a second. **Undo** in the panel restores the files a turn
changed. Live sculpting such as a dug cave is undone with `Ctrl+Z`.

The chat runs through a local [OpenCode](https://opencode.ai) server. The
same editing tools are also available to any other AI agent as an MCP server
(`./build/vf_mcp`). [AI editing](docs/ai-editing.md) explains how to set
both up.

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
| [`docs/ai-editing.md`](docs/ai-editing.md) | chat backend, tool normalization, MCP protocol reference |
| [`docs/tooling.md`](docs/tooling.md) | full CLI / env reference, baker, `start.sh` |
| [`docs/testing.md`](docs/testing.md) | test gates, suite breakdown, debug workflows |
| [`docs/contributing.md`](docs/contributing.md) | invariants, conventions, gotchas, how-to recipes |


Coding agents should also read [`AGENTS.md`](AGENTS.md).
