# AI editing

Voxelforge can be edited by an AI agent, either from the chat in the app's
sidebar or from any MCP-capable agent outside the app. Both use the same
toolbox: the `vf_mcp` server. This page explains how that works, how to set it
up, and what every tool does.

> **For agents:** load `.opencode/skills/vf-mcp/SKILL.md` before editing a
> world. It is the hands-on guide: which tool to use when, authoring recipes,
> anchors and textures, and how to verify a result.

## How it fits together

```
 sidebar AI chat ──► OpenCode server ──► "voxelforge" agent ──┐
                                                              ├─► vf_mcp (MCP over stdio)
 any other MCP agent ─────────────────────────────────────────┘        │
                                                                       │
       ┌────────────────────────── data lane ──────────────────────────┤
       ▼                                                               │
 scenery/<name>/*.vxw, world.json  ──(app reloads within ~1 s)         │
                                                                       │
       ┌────────────────────────── store lane ─────────────────────────┘
       ▼
 scenery/<name>/mcp_intents.jsonl ──► running app executes the edit with its
                                      own brush, undo and GPU patch code
                                      ──► results in mcp_results.jsonl
```

The tools change the world in one of two ways (lanes):

| | **Data lane** | **Store lane** |
|---|---|---|
| Examples | `write_object`, `add_box`, `recolor_layer`, `paint`, `set_layer_transform` | `stamp`, `dig_cave`, `view_click`, `quick_edit` |
| What changes | layer `.vxw` files and `world.json` | the running app's voxel store |
| Visible | after the next reload (~1 s) | on the next frame |
| Saved as | tracked scenery content | `runtime_edits.vxw` (not in git) |
| Undo | the AI panel's per-turn Undo (restores the files), or `snapshot` / `restore_snapshot` | the app's undo stack (`Ctrl+Z`, `view_undo`) |
| Needs a running app | no | yes |

Use the data lane for content that should last. Use the store lane for fast,
undoable sculpting. `commit_overlay` copies store additions and paint into
`ai_edits.vxw`. It can't keep deletions, because a layer file can't store
"air". A permanent cave therefore needs a layer of rock with an opening, not
a carved hole.

## Setup

### In-app chat

The **AI** section (`Ctrl+6`) is a thin client of a local
[OpenCode](https://opencode.ai) server. It doesn't call a language model
itself.

1. Start an OpenCode server (see OpenCode's own documentation). The app finds
   it through OpenCode's service file
   (`~/.local/state/opencode/service.json`) and uses HTTP Basic auth from it.
2. The repo's `.opencode/opencode.json` registers `vf_mcp` and the
   `voxelforge` agent (`.opencode/agents/voxelforge.md`). That agent may only
   use the `voxelforge_*` tools and read-only code search. It can't run shell
   commands, edit files or use git.
3. Open the app, select a spot with `Ctrl` + left click, and type a request.

| Variable | Effect |
|---|---|
| `VF_OPENCODE_URL` | server address (default `http://127.0.0.1:49374`) |
| `VF_OPENCODE_PASSWORD` | password, if not taken from the service file |
| `VF_OPENCODE_MODEL=provider/id` | pin the model (overrides the panel's choice) |

What the panel does:

- **One session per scenery.** Session ids and the chosen model are stored in
  `.opencode/voxelforge_sessions.json`.
- **The selection goes with every prompt.** The selected voxel is added as a
  `[UI context: selected voxel cell …]` line, so "here" means that spot.
- **Undo per turn.** Before each prompt, the panel copies `world.json`,
  `ai_edits.vxw` and every layer file to `/tmp/opencode/ai_undo/<pid>/<turn>/`.
  **Undo** restores them and reloads the world.
- **Screenshots in the chat.** Images the agent renders (in
  `workspace/screenshots/`) are shown on its tool cards.
- **Model picker.** The default is a free model. **All** lists the full
  catalogue.
- **Text size.** The **Text** slider (0.8–2.5, default 2.0) scales the whole
  interface and is saved as `uiFontScale`.
- `Enter` sends, `Shift+Enter` adds a new line. If a turn never finishes, a
  two-minute watchdog re-enables **Send**.

**Known limitation:** the MCP server runs inside OpenCode's environment, so
it follows `scenery/last.json`, not a one-off `--scenery` or `VF_SCENERY`
given to the app. Normal launches agree; scratch copies may not.

### Any other MCP agent

Register the stdio server:

```json
{ "command": "./build/vf_mcp", "args": [] }
```

Quick check from a shell:

```sh
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/list"}' | ./build/vf_mcp
```

Call `help` for the full catalogue with exact argument signatures.

## Coordinates and anchors

- **Lattice cells** are integers `[0..1023]` on each axis. World positions
  are metres, with the world centred on 0 (±51.2 m). One cell is 0.1 m.
- An **anchor** is the cell where a new object's **bottom centre** sits.
  Instead of an anchor you can pass `"ground": [x, z]` (metres) to drop onto
  the terrain.
- Camera arguments such as `render_shot`'s `cam` are
  `[px, py, pz, tx, ty, tz]`: a position and **a point to look at**, not
  angles.
- Materials are palette ids. Call `list_materials` for names and colours.
  Never assume an id. The primitive `add_*` tools and `write_object` clamp
  material ids to 0–15.

## Tool reference

The `vf_mcp` server implements these tools (as of this writing). `help`
prints the authoritative list with signatures.

### Look and inspect

| Tool | What it does |
|---|---|
| `help` | the full tool catalogue with exact signatures |
| `world_info` | world constants: size, voxel size, water level, grid, materials |
| `describe` | one-call answer for a cell: owning layer or terrain, material, whether it was live-edited, component bounds, and which lane to use |
| `probe` | signed distance and material at a world point |
| `ground` | terrain height at `[x, z]` and a suggested anchor |
| `surface_scan` | top solid height and material for every column in an x/z rectangle |
| `probe_region` | solid/air counts and a material histogram for a lattice box |
| `is_connected_to_air` | whether the air at a cell connects to the outside (bounded search) |
| `will_persist` | whether a Delete carve at a cell survives a world reload |
| `list_materials`, `list_textures`, `list_models` | palette, texture bindings, importable meshes |
| `list_sceneries` | scenery folders, with the active one marked |

### Layers

| Tool | What it does |
|---|---|
| `list_layers` | every layer with its enabled state |
| `get_layer`, `inspect_layer`, `layer_stats` | one layer's settings, bounds, voxel count and material histogram |
| `read_object` | dump an object layer's voxels for checking or round-tripping |
| `enable_layer` | turn a layer on or off (not terrain) |
| `set_layer_transform` | set position, rotation (`rot`/`rotX`/`rotZ` or yaw/pitch/roll) and scale |
| `transform` | preview (`commit:false`) or apply (`commit:true`) a layer move, as the panel's Apply does |
| `place_copy` | copy a layer to the anchor and add it to `ai_edits` (the panel's Import button) |
| `duplicate_layer`, `rename_layer`, `delete_layer`, `delete_object` | file and manifest management |
| `reload_world` | reload the server's cached world |

### Build (data lane)

| Tool | What it does |
|---|---|
| `write_object` | create or overwrite a named object layer, from primitive shapes or explicit cells (up to 200k voxels per call) |
| `add_box`, `add_cylinder`, `add_ellipsoid` | add a primitive to `ai_edits.vxw` |
| `add_stamp`, `add_voxels` | add explicit cells (with optional colour, response and texture slot) relative to the anchor |
| `add_tree` | add a seeded tree as its own layer; the same seed always gives the same tree |
| `add_path` | add a path between two points that follows the terrain |
| `import_mesh` | convert an STL/OBJ file into a voxel layer |
| `recolor_layer` | change material, colour, response or texture slot of existing cells |
| `paint` | recolour a region chosen by box, radius or connected component (`dry_run` first) |
| `delete_voxels` | remove cells from a layer by box, radius or connected component (for example one tree from a forest); **no undo**, so `snapshot` first |
| `delete_edits` | remove cells from `ai_edits` (snapshot-backed; needs `confirm:true`) |
| `clear_edits` | empty `ai_edits.vxw` |
| `snapshot`, `restore_snapshot` | back up and restore a layer file inside the scenery |
| `set_texture` | bind a texture file to a material |

### Live edits in the running app (store lane)

These post an *intent* to the running app and return an id. Fetch the result
with `edit_result` (or `stamp_result`). If no app is running, the id stays
pending.

| Tool | What it does |
|---|---|
| `quick_edit` | turn a plain-language request plus a selection into the right edit |
| `dig_cave` | dig a natural cave at a spot in one call (mouth, tunnel, chamber, optional dripstones) as one undo step; returns its report inline |
| `stamp` | one brush stamp: `carve`, `add`, `delete`, `paint` or `smooth` |
| `view_pick` | click a screen pixel (or a cell) and report what is there |
| `view_click` | use any edit tool at a screen pixel or cell, through the same code as the mouse |
| `view_box` | set or clear the box that limits the brush |
| `view_undo` | undo the last stroke |
| `view_clear` | clear all live edits (the old overlay is kept as a `.cleared-<timestamp>` backup) |
| `commit_overlay` | turn live additions and paint into `ai_edits.vxw` and clear the overlay |
| `edit_result`, `stamp_result` | fetch the report for an intent id |

A `screen: [x, y]` target is resolved exactly as a mouse click would be, so a
pixel picked from a screenshot hits the same cell.

### Camera, settings and screenshots

| Tool | What it does |
|---|---|
| `render_shot` | render a new headless frame to a PPM (reads the files on disk, so live store edits only show if saved) |
| `capture_screen` | capture the running app's window, including the sidebar, to a PNG |
| `diff_shots` | pixel-diff two shots |
| `region_stats` | count pixels in an image by a simple colour rule |
| `camera_pose` | read the running app's current camera |
| `get_ui`, `set_ui` | read or change saved UI settings (see below) |
| `set_sun` | set the sun's elevation and azimuth |
| `set_scenery` | switch the running app to another scenery |

### Micro objects and animation

| Tool | What it does |
|---|---|
| `list_micro` | micro object layers and their placement |
| `inspect_rig` | the skeleton derived for a micro object |
| `set_pose` | set a static pose: flat list of `bone, rx, ry, rz` in degrees |
| `set_layer_behaviour` | set a behaviour (`""` or `"grazer"`) or command (`walk`, `run`, `graze`, `stop`, `auto`) |
| `clip_key` | write a bone keyframe into an animation clip |
| `fur_stats` | fur card counts per micro object |

### Lights (retired)

`list_lights` and `remove_light` still work on old manifests, but authored
point lights are ignored by the renderer. `add_light` and `update_light` are
disabled. To light a scene, use emissive materials or the sun and moon.

## Saved UI settings (`"ui"` in `world.json`)

`vf_mcp` runs in its own process, so it changes app settings by writing a
`"ui"` block into `world.json`. The app reads that block on its regular poll
and applies only the values that changed in the file, so a slider you just
moved isn't reset by an unrelated edit. At startup the block is applied before
`VF_*` environment overrides, so scripted flags still win.

Keys (all optional; `set_ui` changes only the ones you pass):

- **Rendering:** `renderFlags` (bitmask: 0 AO, 1 shadows, 2 flora, 3 water,
  5 SSR, 6 SSAO, 7 detail normals, 8 enclosure, 9 terrain interpolation,
  10 auto exposure, 11 transmission, 13 photo cards), `backend`
  (`"splats"` | `"svo"`), `taa`, `volFog`, `motionBlur`, `dof`, `linearFx`,
  `autoExposure`, `exposure` (0.1–4), `tonemapLook` (0–2), `ssaoStrength`,
  `ssaoRadius`, `ssaoBlur`, `ssaoDebug`, `splatRadius` (0.5–2), `edgeBlend`,
  `edgeShrink`, `edgeFill`, `edgeBridgeSize`, `cornerFill`, `lightBudget`,
  `lightK`
- **Camera:** `camSpeed`, `camPos` `[x,y,z]` (or `camX`/`camY`/`camZ`),
  `camTarget` `[x,y,z]`, `camYaw`, `camPitch`
- **Fur:** `furEnabled`, `furPerCell`, `furLength`, `furWidth`, `furCurl`,
  `furCycles`, `furTilt`, `furSss`
- **Brush:** `brushMode`, `brushWidth`, `brushDepth` (voxels),
  `brushMaterial`, `smoothStrength`, `falloffCurve`, `smoothPreserveVolume`
- **Other:** `scenery` (switch worlds the same way the panel does)

**Placing the camera:** prefer `camPos` together with `camTarget`. The app
derives the angles itself, and a full target overrides `camYaw`/`camPitch`.
If you do set angles, they are degrees in the app's convention: yaw 0 looks
along +X, positive yaw turns toward +Z, and positive pitch looks up. `get_ui`
returns the *saved* pose; `camera_pose` returns where the camera is *now*.

The sun has its own block (`set_sun`). It is applied only when the file value
changes, so pressing `P` in the app isn't overridden on every poll.

## Textures on cells

All three levels are data and reload automatically:

1. `set_texture {mat, file, scale, …}` binds an image to a whole material.
2. New cells from `add_voxels` / `write_object` can carry `tex`, a texture
   slot that overrides the material's own texture for that cell.
3. Existing cells: `recolor_layer {layer, tex: N}` sets the override
   (`tex: 0` clears it). `read_object` prints `tex`, so read → modify → write
   keeps it.

Slots 9–15 are the emissive (glowing) range. Surfels are generated from the
voxels, so a texture change reaches them on the next reload.

## Protocol details

- Transport: newline-delimited JSON-RPC 2.0 over stdio. **All logging goes to
  stderr**, because stdout is the transport.
- Methods: `initialize` (protocol version `2024-11-05`), `ping`,
  `tools/list`, `tools/call {name, arguments}`. Notifications are ignored;
  unknown methods return error `-32601`.
- Results are `{content: [{type: "text", text: …}], isError?}`.
- The server keeps its own copy of the world for queries and reloads it when
  files change on disk.
- Unknown tool names are run through a fuzzy matcher (for example
  `create_box` maps to `add_box`), so loosely named calls still work.

Example by hand:

```sh
echo '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"add_box",
      "arguments":{"ground":[3,9],"size":[6,4,6],"material":4}}}' | ./build/vf_mcp
```

Remove one tree from a forest layer (preview first, then run again without
`dry_run`):

```sh
echo '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"delete_voxels","arguments":{"layer":"isle_forest","anchor":[444,559,481],"component":true,"dry_run":true}}}' | ./build/vf_mcp
```

The tests for this path are `tests/mcp_view_check.py` (group `test-mcp`).
Background: `.opencode/wiki/concepts/mcp-intent-bridge.md`.

## `EditableWorld` (C++ API behind `ai_edits.vxw`)

`src/voxel/editable_world.{hpp,cpp}` owns `scenery/<active>/ai_edits.vxw` and
its manifest entry. Every anchor is a **bottom-centre lattice cell**.

```cpp
EditableWorld(std::string assetDir = VOXELFORGE_ASSET_DIR);

bool   load();                   // read ai_edits.vxw (missing is fine)
bool   save() const;             // write it and make sure the manifest lists it
bool   ensureManifest();         // add the ai_edits entry if absent
void   enableInManifest() const; // set enabled=true (done on the first edit)

std::vector<VoxelRecord> makeBox(glm::ivec3 anchor, glm::ivec3 sizeVox, uint8_t mat) const;
std::vector<VoxelRecord> makeBoxMeters(glm::ivec3 anchor, glm::vec3 sizeM, uint8_t mat) const;
std::vector<VoxelRecord> makeEllipsoid(glm::ivec3 anchor, glm::vec3 radiusM, uint8_t mat) const;
std::vector<VoxelRecord> makeCylinderY(glm::ivec3 anchor, float radiusM, float heightM, uint8_t mat) const;
std::vector<VoxelRecord> makeStamp(glm::ivec3 anchor, const std::vector<StampCell>& cells) const;

size_t importLayer(const std::string& vxwPath, glm::ivec3 anchor);
size_t append(const std::vector<VoxelRecord>&);   // first wins on duplicates
size_t appendBox(glm::ivec3 anchor, glm::ivec3 sizeVox, uint8_t mat);
void   clear();                                   // empty the layer and save
```

- Shapes keep only cells within ±0.20 m of the surface (shells), like the
  baker. Loading fills the inside.
- `makeBox`: `sizeVox` includes the anchor cell; y grows upward, x and z
  spread around it.
- `makeEllipsoid` sits its bottom pole on the anchor.
- `importLayer` moves a copy of another layer so its bottom centre lands on
  the anchor. This is the only way to place a baked layer somewhere else;
  enabling a layer shows it where it was baked.

## Legacy direct-LLM chat

`src/ai/ollama_client.*`, `tools.hpp` and `system_prompt.hpp` implement the
older chat that talked straight to Ollama or an OpenAI-compatible server
through six tools (`create_box`, `create_cylinder`, `create_ellipsoid`,
`create_stamp`, `list_world`, `probe`). **The in-app panel no longer uses
it.** It remains for tests (`test_chat_tools.cpp`) and for the fuzzy
tool-name matching that `vf_mcp` shares. Don't extend it.

The app still accepts its settings, `VF_LLM_URL` / `VF_LLM_MODEL` (or
`--llm-url` / `--llm-model`), but they have no effect on the AI panel. A URL
ending in `/v1` selects the OpenAI chat endpoint; anything else uses Ollama's
`/api/chat`.
