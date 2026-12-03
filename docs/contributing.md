# Contributing

This page collects the rules the code depends on, the coding conventions,
the traps that have bitten before, and step-by-step recipes for common
changes. Read [Architecture](architecture.md) first. `AGENTS.md` holds the
full, detailed version of these rules.

## Rules that must not break

Breaking any of these is a bug, even if the tests happen to pass.

1. **Geometry comes only from `.vxw` records.** Everything passes through
   `LayeredWorld` → `VoxelField` / `ChunkStore`. Don't add hand-written scene
   geometry to C++ or GLSL, and don't add a dense reference ray marcher.
2. **Content is data.** Never hard-code material ids, layer names, positions
   or texture files in C++ or GLSL. Read them from `world.json` and the shared
   manifests.
3. **Some constants are load-bearing.** `WORLD = 102.4`, `VOXEL = 0.1`,
   `CHUNK_N = 64`, `GRID_N = 16`, `BRICK_N = 8` and `WATER_LEVEL = -0.9`
   (`src/voxel/common.hpp`) are baked into file headers, the SVO layout and the
   shaders. Changing one means updating the height-map encoding, the `.vxw`
   meta checks and the shader constants together.
4. **The palette is mirrored.** `kPaletteN` and the palette, reflectance and
   emissive tables exist in `src/voxel/common.hpp` and in
   `shaders/common_base.glsl`. They must match exactly, and so must the
   texture-atlas layer count.
5. **GPU layouts are contracts.** The 80-byte surfel (`common_surfel.glsl` is
   the decoder every shader uses), the brick word packing, the handle
   encoding and the push-constant block are specified in
   [Rendering](rendering.md). Live editing and the full bake must use the same
   normal rule.
6. **SVO edge cases.** A brick voxel is solid when `raw <= 0`. A
   `ChunkPool` root of `-2` means a solid terminal, so don't test
   `root < 0` for "empty". SVO handles are chunk-local.
7. **Micro objects stay separate.** They never enter `VoxelField` or
   `ChunkStore`.
8. **Results are deterministic.** Variation comes only from the `hash2`
   noise family: no clock time or random state in geometry. Synthesis order
   must be stable (`VF_TRACE` hashes check this). Headless shots must be
   reproducible.
9. **Baking is explicit.** Nothing may run `heightmap_gen` automatically.
   Missing terrain must produce a clear "run `ninja -C build world`" error.
10. **Every manifest field round-trips.** A new `WorldLayer` field must also
    be written by `writeManifest`. Otherwise it silently disappears after one
    app run.
11. **Files are written safely.** Every manifest and `.vxw` writer writes a
    uniquely named temp file and renames it (`worldfile::tempPathFor`).
    Never write those files in place.

## Don't lose data

Some mistakes delete work silently:

- **`ninja clean` deletes tracked scenery files.** Never run it. Restore
  with `git checkout -- scenery/`.
- **Headless runs can overwrite brush edits.** Set
  `VF_OVERLAY_PATH=/tmp/…` for every scratch run. The app has guards (it
  keeps `*.bak-shrink-<ts>` and `*.unreadable-<ts>` copies), but don't rely
  on them.
- **The app rewrites `world.json`.** After a test that toggles layers, check
  `git diff scenery/`. Never disable a feature by deleting a manifest key.
- **The working tree is shared** with other sessions. `git add` exact paths,
  never whole directories. Don't `rm` globs near files you don't own. Only
  `pkill` processes you started (`pkill -f "build/[v]oxelforge"`).

## Code conventions

- C++20 with `-Wall -Wextra`. Namespaces: `vf::voxel`, `vf::ai`, and `vf`
  for render/rhi/platform code.
- Each header starts with a plain `//` comment stating its purpose and
  invariants (see `voxel_field.hpp`, `worldfile.hpp`). There is no Doxygen.
- Keep logic header-only where that makes it unit-testable without app
  dependencies (`ai/tools.hpp`, `voxel/common.hpp`).
- Log with spdlog. `vf_mcp` logs **only to stderr**, because stdout is its
  protocol channel.
- Dependencies come only through CMake FetchContent. Vendored headers under
  `external/` (stb) are the exception.
- Source files are listed explicitly in `CMakeLists.txt`; add new `.cpp`
  files there.
- Build sidebar UI from `ui/ui_types.hpp` and `ui/ui_primitives.*`, not
  ad-hoc ImGui.
- Frame order belongs in `frame/run.cpp` only.
- Keep diffs small, single-purpose and in the surrounding style.

## Known traps

| Trap | Detail |
|---|---|
| No validation layers | Vulkan validation isn't installed on the dev machine. The checks are the self-test, the visual gates, unit tests and `VF_TRACE`. |
| ImGui + dynamic rendering | `ImGui_ImplVulkan_RenderDrawData` must be wrapped in the app's own `vkCmdBeginRendering` / `vkCmdEndRendering` (LOAD op on the swapchain view). Without it the UI silently draws nothing. |
| Present mode | IMMEDIATE by default (MAILBOX deadlocks on NVIDIA + X11), with one acquire semaphore per swapchain image. |
| `imgui.ini` | It saves panel layouts and can push panels off-screen. Delete it to reset. |
| Quantised distances | `VoxelField::sample` returns int8-quantised object distances, and `uObjVol` is coarser (0.4 m). Neither is good enough for shading normals; use brick SDFs. |
| Hollow shells | Objects are stored as shells and filled on load by a flood fill from outside. An interior that should stay hollow (a house you can walk into) must connect to the outside, for example through an open door, or it fills solid. |
| `rot` vs `rotDeg` | The manifest key is `"rot"`; the C++ field is `rotDeg`. |
| Layer priority | Manifest order: the first layer to claim a cell wins. A terrain change forces a full rebuild; other layers rebuild only their dirty chunks. |
| Stale objects | If `ninja` says "no work to do" or a failure names a line you didn't touch, `touch` the file and rebuild. |

## Recipes

### Add an MCP tool

1. Write the handler in `struct Server` in `src/ai/mcp_server.cpp`.
2. Register it in `toolSchemas()` (name, description, input schema).
3. Dispatch it in `callTool()` and add it to `kNative`, so the fuzzy name
   matcher leaves it alone.
4. If it needs the running app, post an intent and handle it in
   `src/app/edit/mcp_intents.cpp`.
5. Document it in [AI editing](ai-editing.md#tool-reference) and in
   `.opencode/skills/vf-mcp/SKILL.md`. Try the tool by hand: no automated test covers it.

### Add an object to a scenery

Objects are data, so you don't need to touch C++:

- **From an agent:** `write_object`, `add_tree`, `import_mesh`, or the
  primitive `add_*` tools (see [AI editing](ai-editing.md)).
- **From a mesh:** the **Mesh** sidebar section, or `vf_mesh2vox` for a
  reproducible command (see [Tooling](tooling.md#stl--obj-mesh-import)).
  Re-importing over an existing layer keeps its pose in `world.json`.
- **From an existing layer:** **Import copy at anchor** in **World**, or
  `place_copy`.

Check the result without a GPU:
`./build/vf_slice --axis z --center X Y Z --span 10` and
`./build/voxelforge --probe X Y Z`. Then confirm with a close `--shot`. The
full authoring loop is in `.opencode/skills/voxel-object/SKILL.md`.

### Add or change a material

1. Change the palette, reflectance and (if it glows) emissive entries in
   `src/voxel/common.hpp` **and** `shaders/common_base.glsl`. If you change
   `kPaletteN`, update the texture-atlas layer count as well.
2. If agents should be able to use the new id, widen the material clamps
   in `src/ai/mcp_server.cpp` (`std::clamp(mat, 0, 15)` in `addShape` and
   `writeObject`).
3. Bind a texture in the scenery's `world.json` `textures` table, not in
   code.
4. Run `ninja -C build check` and look at the result.

### Add a sound or a spoken line

Which file plays where is data in the scenery's `game.json`
([Game mode → Sound](game.md#sound)).

1. For a downloaded effect, add its source to `tools/make_sounds.py` and
   `audio/CREDITS.md` (check the licence), then run the script.
2. For a line, add it to `audio/lines.json` and run `tools/make_voices.py` with
   its id.
3. Name the file in `game.json` under `audio.sounds` or `audio.voices`, and use
   it from an effect, an item or an emitter.
4. Run `ninja -C build check`. The mixer tests render into buffers, so nothing is heard.

### Change a world constant

Follow rule 3 above, regenerate the baked data, and run the world, surfel and
visual groups. Expect to update test fixtures, because probes use absolute
coordinates.

### Touch the reload path

Layer polling and immediate reloads both end in `applyWorldReload()`: wait
for the GPU to go idle, swap the SVO buffers, re-upload the terrain and shadow
data, re-apply the overlay, rescan the layer list. Any new GPU data derived
from the world must be refreshed there too.

## Before you finish

- [ ] The rules above still hold.
- [ ] `ninja -C build` is clean.
- [ ] The smallest covering test group(s) pass (see [Testing](testing.md)).
- [ ] New behaviour has a unit test where practical.
- [ ] `git diff scenery/` shows no unintended changes.
- [ ] Docs are updated if a contract changed: these pages, `AGENTS.md`, the
      README.
