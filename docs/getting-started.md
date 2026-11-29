# Getting started

This page takes you from a fresh checkout to flying around and editing a
world. It also lists every control and the fixes for common problems.

## Requirements

- Linux with a **Vulkan 1.3** GPU (a dedicated GPU is strongly recommended)
- CMake 3.24 or newer, Ninja, and a C++20 compiler
- `glslangValidator`, which compiles the shaders
- Python 3, used by the test suite
- Optional, for 3D audio in the game: OpenBLAS and LAPACKE
  (`libopenblas-dev`, `liblapacke-dev`)
- Optional: an [OpenCode](https://opencode.ai) server, for the in-app AI
  assistant (see [AI editing](ai-editing.md))

You don't need to install any libraries. CMake downloads spdlog, GLFW, glm,
VMA, doctest and Dear ImGui during configuration.

## Build and run

```sh
cmake -S . -B build -G Ninja   # configure once
ninja -C build                 # build the programs and compile shaders
ninja -C build world           # bake the default terrain (once per checkout)
./build/voxelforge             # start the editor
```

`ninja -C build world` is a separate step on purpose. It runs the terrain
baker (`heightmap_gen`), which writes three files into
`scenery/LakesideHamlet/`:

| File | What it is |
|---|---|
| `heightmap.png` | the terrain height map (2048 × 2048, 16-bit, 5 cm per pixel) |
| `landscape.vxw` | the terrain surface as voxels |
| `world.json` | the layer list; existing entries such as `ai_edits` are kept |

The baker never runs on its own: not during a normal build, not in tests, not
from `start.sh`. If the files are missing, the app stops with
`run 'ninja -C build world' to bake assets`.

> **Never run `ninja clean` or `ninja -t clean`.** The baked files are
> tracked in git, and a clean deletes them. If that happens, restore them with
> `git checkout -- scenery/` rather than baking again.

### Choosing a world

The app opens the world you used last. The first time, that is
`LakesideHamlet`. Pick another world for a single run like this:

```sh
./build/voxelforge --scenery LighthouseIsle
```

or switch worlds inside the app from the **World** section of the sidebar. See
[Sceneries](sceneries.md) for how the choice is remembered.

## Your first five minutes

1. **Look around.** Hold the right mouse button and move the mouse. Fly with
   `W` `A` `S` `D`; `E` goes up, `Q` goes down. Hold `Shift` to go faster.
2. **Open the sidebar sections.** Click the icons on the left rail, or press
   `Ctrl+1` … `Ctrl+7`.
3. **Dig a hole.** Press `Tab` to turn on the brush. In **Edit**, choose
   **Carve**, then left-click on the ground. Hold and drag to keep carving.
   Press `Ctrl+Z` to undo.
4. **Switch renderers.** Press `F` to step through smooth surfels, raw voxels
   and 3D Gaussian splats.
5. **Turn on a layer.** In **World**, tick a layer's checkbox to add it to the
   scene. The change is saved to `world.json` and appears within about half a
   second.

## Playing the game

`./play.sh` builds if needed and starts Castaway, the game on LighthouseIsle, in
fullscreen. It has its own controls and menus; the table below is for the
editor. See [Game mode](game.md).

The game has sound, music and speech. With headphones, leave **Options → Sound →
3D audio** on; for loudspeakers, switch it off. `VF_NO_AUDIO=1 ./play.sh` starts
it silent.

## Controls

### Moving

| Input | Action |
|---|---|
| `W` `A` `S` `D` | fly forward / left / back / right |
| `E` / `Q` | fly up / down |
| right mouse button + move | look around |
| `Shift` / `Ctrl` (held) | fly 3.5× faster / 4× slower (base speed: **Render → View → Speed**) |
| mouse wheel | scroll the sidebar |

### Editing

| Input | Action |
|---|---|
| `Tab` | turn the edit brush on/off (also opens **Edit**) |
| left mouse button | apply the brush; hold and drag to keep stamping |
| `+` / `-` (brush on) | brush width ±1 voxel; with `Shift`: depth (or strength for Smooth) |
| `Shift` + left drag | draw a box; the brush then only affects voxels inside it |
| `X` | remove that box |
| `Ctrl+Z` | undo the last stroke |
| `Ctrl` + left click | select a voxel; the AI uses it as the build spot |

Brush types are chosen in the **Edit** section, not with letter keys (those
keys move the camera):

| Brush | What it does |
|---|---|
| **Carve** | scoops a cylinder-shaped hollow into the surface, as deep as the brush depth |
| **Add** | builds a dome of material on the surface |
| **Delete** | removes every voxel inside the brush ball |
| **Paint** | recolours voxels with the selected material |
| **Smooth** | flattens bumps and fills dents toward a best-fit plane |
| **Rotate** | click an object, drag one of its three rings, then press **Apply** |
| **Move** | click an object, drag a coloured X/Y/Z handle, then press **Apply** |

Brush edits are saved to `scenery/<name>/runtime_edits.vxw` when you release
the mouse. **Clear live edits** in the Edit section removes them all. The old
file is kept as `runtime_edits.vxw.cleared-<timestamp>`, so you can copy it
back if you change your mind.

### Rendering

| Input | Action |
|---|---|
| `F` | cycle renderer: surfels → SVO voxels → 3D Gaussian splats |
| `N` | temporal anti-aliasing (TAA) on/off |
| `[` / `]` | shrink / grow the surfel disks |
| `+` / `-` (brush off) | exposure up / down |
| `T` | cycle the tone-mapping look |
| `P` | day ↔ night |
| `G` / `H` | screen-space reflections / ambient occlusion |
| `B` | texture detail normals |
| `J` / `K` / `L` | volumetric fog / motion blur / depth of field |
| `1` … `5` | toggle individual render features (AO, shadows, flora, water, …) |
| `0` | reset render features to the defaults |

### Sidebar

| Input | Action |
|---|---|
| `Ctrl+1` … `Ctrl+7` | Edit, World, Render, Textures, Mesh, AI, Animate |
| `Ctrl+B` | collapse the sidebar to its icon rail |

`Esc` does not quit, so you can't close the app by accident. Use the window's
close button.

## A tour of the sidebar

| Section | What you do there |
|---|---|
| **Edit** | pick a brush, size and material; undo; clear live edits |
| **World** | switch scenery; enable/disable layers; place a copy of a layer at the selected voxel (**Import copy at anchor**); rotate or move a layer; **Rescan assets** to pick up new files |
| **Render** | renderer, lighting, sun/day-night, post effects, camera speed |
| **Textures** | assign photo textures to materials |
| **Mesh** | turn an `.stl` or `.obj` model into a voxel layer (see [Tooling](tooling.md#stl--obj-mesh-import)) |
| **AI** | chat with the assistant (see [AI editing](ai-editing.md)) |
| **Animate** | pose and keyframe rigged micro objects (see [Tooling](tooling.md#animation-studio---anim)) |

The terrain layer (`landscape`) can't be turned off. Every world needs ground.

## Running without a window

These modes render off-screen and exit, so they work over SSH or in scripts.
See [Tooling](tooling.md#voxelforge) for all flags.

```sh
./build/voxelforge --shot out.ppm --cam X Y Z TX TY TZ  # save one frame (camera at XYZ looking at TXTYTZ)
./build/voxelforge --selftest --width 640 --height 360  # quick render sanity check
./build/voxelforge --smoke 500                          # render N frames and print timings
./build/voxelforge --probe X Y Z                        # print what is at a point; needs no GPU
```

Pick an anchor with `Ctrl+LMB`, then ask for *"a 3×3 wood crate"* or *"a small
rock"*. Tool calls execute against the world and reload instantly. Full details:
[AI editing](ai-editing.md).

External MCP clients register the stdio server once:

```json
{ "command": "./build/vf_mcp", "args": [] }
```

Edits land in `assets/ai_edits.vxw`; a running app picks them up within ~0.5 s.

> **Scratch renders can overwrite your edits.** A headless run that edits
> the world saves `runtime_edits.vxw` in the active scenery. Point it at a
> scratch file with `VF_OVERLAY_PATH=/tmp/scratch.vxw`.

## Headless modes

All of these exit cleanly without a window manager (details in
[Tooling](tooling.md#voxelforge-cli)):

```sh
./build/voxelforge --selftest --width 640 --height 360   # acceptance check
./build/voxelforge --smoke 500                           # N frames + timings
./build/voxelforge --shot out.ppm --cam X Y Z TX TY TZ   # single frame
./build/voxelforge --probe X Y Z                         # field query, no GPU init
VF_SAVE_DIR=/tmp/vf-save VF_GAME_SCRIPT=tests/game/castaway.script \
    ./build/voxelforge --game --new-game \
    --scenery LighthouseIsle --smoke 100000              # a scripted play-through
```


## Troubleshooting

| Problem | Cause and fix |
|---|---|
| `… missing - run 'ninja -C build world'` | The terrain isn't baked. Run `ninja -C build world`. |
| Crash or freeze on present (NVIDIA + X11) | MAILBOX presentation deadlocks on that setup, so the default is IMMEDIATE. Override with `VF_PRESENT=immediate` or `VF_PRESENT=mailbox`. |
| Panels missing or off-screen | Window layouts are saved in `imgui.ini`. Delete it to reset them. |
| The whole interface is blank | The frame loop must wrap ImGui drawing in its own dynamic-rendering pass. If you changed `src/app/frame/`, check that wrap. |
| The game is silent | Check **Options → Sound** and that `VF_NO_AUDIO` is not set. Without a usable output device the game runs silently and says so in its log. |
| Sounds only pan left and right with 3D audio on | The build found no OpenBLAS or LAPACKE. Install `libopenblas-dev` and `liblapacke-dev`, run `cmake -S . -B build` again and rebuild. |
| AI chat says it can't connect | The OpenCode server isn't running or can't be found. See [AI editing → Setup](ai-editing.md#setup). |
| AI edits don't appear | Check that the `ai_edits` layer is enabled in **World**. Files are polled about twice a second. |
| A shader change has no effect | Shaders compile to `build/shaders/*.spv`. Rebuild with `ninja -C build`. |
| `ninja` says "no work to do" after a change | `touch` the changed file and build again. |

## Next steps

- [Sceneries](sceneries.md): how worlds are stored and switched
- [AI editing](ai-editing.md): let the assistant build for you
- [Architecture](architecture.md): how the program works inside
