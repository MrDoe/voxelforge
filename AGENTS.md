# AGENTS.md

> **Scope:** The project renders the voxel world primarily with **Gaussian
> surfels** rasterized from `.vxw` records, with the chunked-SVO raymarcher
> kept as the pixel reference (`--mode svo`). The dense reference raymarcher
> and all analytic runtime geometry are **gone** — geometry is derived solely
> from `.vxw` records via `VoxelField` (`docs/history/rework.md`). Keep this
> invariant in every change.
>
> **Full developer documentation lives in `docs/`** (start at
> `docs/index.md`): architecture, world format, GPU contract, AI/MCP tooling,
> testing gates, contributing guide. This file stays the authoritative quick
> convention sheet for coding sessions.

## Build
- Requires Vulkan 1.3, `glslangValidator`, CMake ≥3.24, Ninja, Python3.
- Primary build dir is `build`. All deps via FetchContent (spdlog, glfw, glm,
  VMA, doctest, imgui).
- `ninja -C build` builds binaries + compiles shaders to `build/shaders/*.spv`
  (target `vf_shaders`, `--target-env vulkan1.3`). Shader dir injected via
  `VOXELFORGE_SHADER_DIR`; `VOXELFORGE_ASSET_DIR` points to `assets`.
- `ninja -C build world` bakes the DEFAULT scenery (heightmap +
  `landscape.vxw` + `world.json` into `scenery/LakesideHamlet/`) via
  `tools/heightmap_gen.cpp`. Purely an explicit extra tool:
  never wired into the default build, tests, or `start.sh` — after a clean
  checkout or deleting assets you must run it, or the app/tests exit with
  "run ninja -C build world".
- **Stale objects**: after editing a file, `ninja` occasionally reports "no
  work to do" and the binary keeps the previous contents. If a failing test
  names a line that is not in the file you just edited, the object is stale —
  `touch` the file and rebuild. Do not "fix" code that the file says is right.

## Code navigation (OpenCodeRAG) — use FIRST, before any code task
- **Search before you read.** `search_semantic(query)` replaces blind grep/glob. Call it before
  planning, editing, or answering any code question. Use `pathHints`/`languageHints` to focus.
- **Skeleton before read.** `get_file_skeleton(filePath)` before `read` on any file.
- **Usages before edit.** `find_usages(symbolName)` before modifying any function/class/variable.
- **Images via describe.** `describe_image(filePath)` — never read raw image bytes.
- **Quirks.** The quirk store is the project's experiential memory — it is
  searchable, persistent, and shared across sessions. Use it aggressively:
  - `recall_quirks(query)` at the START of any task and whenever you hit an error,
    a failing test, a confusing code path, or need a known pitfall. Query by area
    ("live edit", "micro voxel", "scenery", "build", "shader") — not by symptom.
  - `add_quirk(content)` whenever you discover a non-obvious fact, gotcha, workaround,
    undocumented constraint, design decision, or anything that cost more than one
    attempt. A quirk that saves ONE future session from repeating a mistake is
    worth writing. Include the symptom, the cause, and the fix; tag it with the
    relevant area. Err on the side of recording — a stale quirk can be updated or
    deleted, but a lost insight cannot be recovered.
  - `update_quirk(id, ...)` when a stored quirk is outdated, partially wrong, or
    needs new context (e.g. a path changed, a feature landed, a workaround was
    superseded). Never leave a contradicting duplicate — fix or delete the old one.
  - `delete_quirk(id)` when a quirk is fully obsolete (the bug was fixed, the
    workaround is no longer needed, the feature shipped). Dead quirks pollute
    recall results and waste tokens.
  - **Mandatory capture (do not skip):** a build/test/type-check failure you
    resolve; an undocumented library constraint, peer dep, or workaround; an
    environment-specific requirement (OS, tool version, GPU quirk); a design
    decision that future sessions should remember; a gotcha that cost more than
    one attempt. If you resolved an error and did not add a quirk, the session
    is incomplete.
  - **Mandatory hygiene:** if a recalled quirk is outdated, wrong, or superseded,
    update or delete it instead of adding a contradicting duplicate. The store
    should converge, not accumulate.
  - **Plan phase / start of new work:** run `recall_quirks` for the area you're
    about to touch AND `search_semantic` for the relevant symbols before writing
    any code. This prevents repeating known mistakes and surfaces conventions
    you'd otherwise miss. If recall returns nothing useful, that is itself
    information — the area may be undocumented, and your discoveries should be
    added as new quirks before the session ends.

## Quirk discipline (experiential memory)
The quirk store (`recall_quirks` / `add_quirk` / `update_quirk` / `delete_quirk`)
is the project's institutional memory. It persists across sessions and is searchable.
Treat it as a first-class deliverable, not an afterthought.

- **Recall before you act.** Every task starts with `recall_quirks(area)` + `search_semantic`.
  A session that skips recall repeats mistakes the project already paid for.
- **Capture as you go.** Do not batch quirk-writing to the end — by then details are
  lost. Write a quirk the moment you resolve a non-obvious issue, while the
  symptom/cause/fix are fresh. Include numbers, file paths, and the wrong approach
  that failed (so the next session does not retry it).
- **Update, don't duplicate.** If a recalled quirk is stale or wrong, `update_quirk`
  it in place. A contradicting duplicate is worse than no quirk — it makes recall
  unreliable. If the old quirk is fully obsolete, `delete_quirk` it.
- **Tag for discoverability.** Tags (area, subsystem, feature name) determine
  whether a future `recall_quirks` finds the quirk. Use the same vocabulary as
  the codebase (e.g. "live-edit", "micro-voxel", "scenery", "splat", "svo").
- **Quirks are not wiki pages.** A quirk is a short, specific, actionable note
  ("X does Y because Z; workaround is W"). A wiki page is a synthesized concept
  with cross-references. If a quirk grows beyond a paragraph, promote it to a
  wiki page and delete or thin the quirk.
- **End-of-session checklist.** Before finishing, ask: did I hit any error, discover
  any gotcha, make any design decision, or learn any environment constraint? If
  yes, add quirks. A session that produced code but no quirks is either trivial
  or incomplete.

## Crosstalk (multi-session coordination)
- **Declare yourself early.** Call `crosstalk_status` with a unique human `name` (e.g. "Fur Fixer")
  so peers and the user can address you. Set `role`, `goal`, `summary`, and `workingOn`.
- **Check peers before editing shared code.** `crosstalk_peers` shows active sessions and their
  leases. Work that does not overlap theirs needs no coordination.
- **Talk before you collide.** `crosstalk_send` a short ask; replies are injected into live turns.
  Never force a claim.
- **Lease what you edit.** `crosstalk_claim` on exact paths (no globs). Renew if long, release when done.
- **Shared surfaces:** GPU/display, `build/` tree, `shaders/*.glsl`, `scenery/<name>/runtime_edits.vxw`,
  `scenery/<name>/*.vxw`/`world.json`. Use `VF_OVERLAY_PATH=/tmp/…` for scratch renders.
- **Don't destroy what you didn't create.** Never `ninja clean`, never `rm` globs near peer files,
  never kill processes you didn't start.

## Tooling conventions
Failures here are almost always **harness** mistakes, not code bugs — and each
one costs a whole turn, because the bad call is rejected before any work runs.
- **`edit` takes exactly `path` + `oldString` + `newString`.** All three are
  required; omitting `path` fails schema validation before the edit is even
  attempted, and it fails *identically* on every retry. Put `path` first in
  the argument object. Copy `oldString` verbatim from a read — byte-for-byte.
- **`read`/`grep`/`shell`/`glob`/`edit` are top-level tools only.** Inside
  `execute` (Code Mode) only the catalog tools exist (`tools.search_semantic`,
  `tools.read`, …); reaching for `read`, `edit` or `shell` there fails with a
  no-such-tool error. To page a file inside `execute` use
  `tools.read({filePath, offset, limit})`; at the top level prefer `shell` +
  `sed -n A,Bp` / `grep -n`.
- **Tool arguments are parsed before execution.** An unescaped quote in JS
  passed to `execute` is a *parse* error, so the whole block — every tool call
  in it — silently never runs. Use backtick template strings for content that
  may contain quotes.
- **Same trap one level up:** nested double quotes inside an f-string built for
  a tool argument (`f"... '{k}' ..."`) break the argument before the call is
  made, and retrying the same shape just burns the turn. When a string will
  carry shell/ffmpeg quotes, use `%` formatting (`"... '%s'" % k`) or a
  template literal.
- **`execute` is a sandbox, not a runtime:** no `fs`, no timers, no direct
  I/O, and no `globalThis` / `text()` — build an array and `return` it.
- **Never edit a file a running process is executing.** A background job reads
  its script when it starts, so an edit landing mid-run is picked up
  half-applied and dies on a shape mismatch. `python3 -m py_compile` the file
  first, *then* launch the job.
- **Self-matching `pkill`.** `pkill -f "build/voxelforge"` also matches the
  invoking shell's own command line and kills the entire call. Defeat it with
  a bracket: `pkill -f "build/[v]oxelforge"`.
- **Long jobs: background them, don't poll.** Use `background: true`, say so,
  and stop; the harness notifies on completion. A `sleep`/poll loop in a
  foreground call only burns the timeout — and a sampling wait-loop races other
  work, so wait on the *driver process*, not on a sampled condition.
- **Don't kill processes you didn't start.** If another test driver owns the
  display or the GPU, wait for it or report the conflict; `pkill` on a shared
  binary destroys someone else's in-flight run.
- **On a shared tree, stage the EXACT files — never a directory.** Other
  sessions commit to the same branch, so `git add .opencode/wiki/` (or any
  directory) sweeps their uncommitted work into your commit: the content
  survives, but the attribution is muddled and your commit message does not
  describe what is in it. Measured 2026-10-21: three wiki pages from two
  other sessions landed in a commit titled "micro: a micro object is
  selectable". Name every path explicitly, and `git status` before you
  commit. **`git add -p` is not the fix** when two sessions edit the SAME
  page (one wiki page had three authors in a day): the file is shared, so
  the other session's hunks are in it too. Stage the exact path and check
  `git diff --cached --stat` names only what you wrote about.
- **Never `rm` with a glob near a file you depend on.** A tidy-up like
  `rm /tmp/x/*.vxw` will eat a backup you forgot was there, and an *unlabelled*
  backup cannot be told apart from a peer session's identically-named file —
  which is exactly how a live-edit session was lost here on 2026-10-01. Spell
  out the path; `ls -la` the matches first and confirm nothing is newer than
  what you are protecting; name backups so ownership is obvious (e.g.
  `overlay-remnant-619KB-05f4a21e.DO-NOT-RESTORE`); and verify a restore with
  `md5sum`, because matching mtime+size did not prove it.
- **Screenshots and metrics beat descriptions.** A vision caption of a render
  is too coarse to judge a 0.1% artifact and will confidently mislabel the
  cause — prefer numeric masks (luminance silhouettes, hole tests). Two false
  conclusions this session came from images: a "hole" that was really the
  world-wide water plane showing through a 0.2 m grid, and a "bug" that was
  another session's render contending for the GPU.
- **Screenshots go in `tests/screenshots/`** — the local gallery, next to the
  tracked reference shots (`wip/` is for work in progress). Never write them
  to `.opencode/tmp/`, `/tmp`, or the repo root: the gallery is where a human
  looks for them, and a shot outside it is one nobody finds. Scratch renders
  and PPM intermediates can stay in `/tmp/opencode`, but the PNG a person is
  meant to look at belongs in the gallery.
- **Measure, don't theorise.** A failing numeric/geometry assertion: print the
  values (throwaway `g++` binary, `--probe`, `vf_slice`) before proposing a
  cause. Two rounds of float-behaviour guessing on `makeDome` were both wrong;
  one measurement settled it. When compiling a scratch program against
  `editable_world.cpp`, pass `-DGLM_ENABLE_EXPERIMENTAL` (the gtx includes are a
  hard error otherwise) and link `picking.cpp worldfile.cpp chunk_store.cpp
  voxel_field.cpp`.
  Same rule for tooling: a "broken" measurement is usually a broken *probe*
  (a mis-indexed array, a stale window, a baseline captured before the scene
  existed). Confirm the instrument before believing the number.

## Sceneries — the world now lives in `scenery/<name>/`
- **NEVER hardcode scenery items.** No material id, layer name, object/scatter
  file, ground-texture binding, foliage-card name, or world position may be
  baked into C++ or GLSL as a "special case". Scenery-specific facts live in
  DATA: the active scenery's `world.json` (layers, `textures`, `lights`,
  `foliageCards`, poses/behaviours) and the shared library's manifests
  (`assets/textures/cards/cards.json`, etc.), resolved at load time. Code
  provides generic mechanisms that READ those tables; it must work unchanged
  for a new scenery or a re-bound material. Example: a foliage card is bound
  to a ground material by a `{"mat":N,"card":"name"}` entry in world.json,
  joined with the shared cards.json (name -> atlas layer + PNG) and uploaded
  in `matTex[N].w` — the shader samples `matTex[groundMat].w` and knows no
  material or card by name. The old `mId <= 1u`/`mId == 8u` checks in the
  flora path are legacy procedural shading, NOT a pattern to copy for new
  scenery content.
- A **scenery** is a self-contained world folder under `scenery/<name>/`
  holding the manifest (`world.json`), the terrain (`heightmap.png`,
  `landscape.vxw`), every object/scatter/micro `.vxw`, the `micro/` tree (with
  its `.rig`/`.skin`/`.anim` side-cars), the `ai_edits.vxw` chat/MCP layer, the
  shipped `world_all.json`, and the per-scenery live-edit overlay
  (`runtime_edits.vxw`). The shipped default is `scenery/LakesideHamlet/`.
- **`assets/` is now only the SHARED LIBRARY**: `textures/` and `models/`.
  These are bound per MATERIAL (atlas) or per import (STL/OBJ), not per scene,
  so they are material identity, not scenery content, and every scenery shares
  them. The manifest's `textures` table still names files `textures/…`
  relative to the shared dir (`scenery::resolveShared` tries the scenery dir
  first, then the shared library).
- **Runtime path resolution is `vf::voxel::scenery::root()`**, NOT the
  compile-time `VOXELFORGE_ASSET_DIR` (which stays the shared library).
  Resolution order: an explicit `setCurrent`/`--scenery` override, `VF_SCENERY`,
  the pointer file `scenery/last.json` (written on the last switch — the last
  scenery IS the default), the shipped `kDefaultScenery`, first discovered,
  else the shared dir. `--scenery NAME` selects for one launch without
  touching the pointer. The app's manifest/overlay/heightmap/AI-edits and every
  `.vxw` resolve against `root()`; only `textures/` and `models/` use
  `VOXELFORGE_ASSET_DIR` (a micro layer's `meshSource` follows the same shared
  contract: scenery dir first, then `assets/models/`). The World panel's
  SCENERY group switches in-session (flushes the leaving scene's edits, writes
  the pointer, full rollback on failure; headless hook
  `VF_TEST_SCENERY_SWITCH="a,b"`); `--scenery`/`VF_SCENERY` stay for
  one-launch and script selection.

## Assets — tracked (one exception)
- Each `scenery/<name>/` is **versioned** (textures via the shared `assets/`
  library, layer `.vxw` files, `world.json`): the authored scene is the source
  of truth and is not reproducible from code. The only ignored file per scenery
  is `runtime_edits.vxw` — the live-edit session overlay the app rewrites on
  every brush stroke (state, not content; the app loads it explicitly, it is
  never a `world.json` layer). The shared `assets/micro/*.rig` caches are also
  ignored (derived, regenerable).
- **The app REWRITES `scenery/<name>/world.json` from its own layer list.** Every
  app run rewrites the manifest, so a run that started with a toggled layer
  writes that toggle back — and a write can land AFTER a test restored the
  file. Measured 2026-10-21: `tests/micro_check.py` left all three micro
  layers disabled and `git diff assets/` was not empty, because the app's
  write beat the gate's restore. Three rules follow: a test that toggles
  manifest layers must **verify** the restore (re-read the file, retry, and
  say so loudly if it cannot); `git diff scenery/` is the check that the
  shipped scene survived; and a test must **never suppress a feature by
  deleting its manifest key** — write a real no-op value instead (the gate
  writes `"behaviour": "stop"`). A deleted key comes back only if the
  snapshot still had it, so one run that snapshots after the deletion (or
  after an app write) loses the field for good. Measured 2026-10-21: the gate
  popped `behaviour` on its first toggle, a crashed run snapshotted that
  state, and the shipped manifest came back without the grazer — the alpaca
  never walked again. The gate now snapshots whole entries, prints the
  snapshot, and replaces entries whole on restore.
- **Ways to destroy data here — most are now GUARDED, all were silent.** The
  overlay is gitignored and the manifests are tracked, so damage is invisible
  in `git status`; check there before blaming a build.
  1. **Never `ninja -C build clean` (or `ninja clean`).** `build.ninja`
     registers `scenery/LakesideHamlet/heightmap.png`, `world.json` and
     `landscape.vxw` as OUTPUTS of the heightmap_gen custom command
     (targets `world` / `vf_heightmap`), so the versioned authored scene lives
     in the SOURCE tree while being registered as a build product — a clean
     deletes tracked files. Recover with `git checkout -- scenery/…`, **not**
     `ninja -C build world`: a regen rewrites the authored hamlet and is a
     different, unrecoverable change. To force a recompile, `touch` the
     sources (that is also the stale-object fix in Build). *(Unguarded.)*
  2. **A run that stamps writes `scenery/<name>/runtime_edits.vxw`**, and the
     writer serializes `Chunk::edited` only (`serializeEdited`), so a process
     whose edited set is a SUBSET of the file persists a smaller file
     (measured 2026-10-01: 4 chunks / 3.26 MB became 1 chunk / 619 KB). The
     real triggers (re-verified 2026-11-25; `refreshRegion` does NOT set
     `edited`, contrary to an older note here) were: `VF_NO_OVERLAY` skips the
     load but strokes still saved, so the first stroke replaced the whole
     session; a malformed record left `applyEdited` half-applied; a schema
     mismatch loaded nothing and the next stroke overwrote the file.
     **Guards now (2026-11-25):** every save goes through
     `App::queueOverlaySave()` (`src/app/world/store_overlay.cpp`) — with
     `VF_NO_OVERLAY` and no `VF_OVERLAY_PATH`, saving is **disabled** while
     the default file exists (logged once); `applyEdited` is all-or-nothing;
     a file that fails to load is moved to `*.unreadable-<ts>`; the first
     save of a load that would shrink the chunk set copies the file to
     `*.bak-shrink-<ts>`. Still use `VF_OVERLAY_PATH=/tmp/…` for every
     scratch render — the guards are a net, not a sandbox.
  3. **"Clear live edits" / `VF_TEST_CLEAR=1`** used to `remove()` the
     overlay with no backup; it now MOVES it to
     `runtime_edits.vxw.cleared-<ts>` (copy back to restore). Backups are not
     pruned automatically.
  4. **Every manifest/`.vxw` writer is temp+rename with a unique temp name**
     (`worldfile::tempPathFor` = `path.<pid>.<n>.tmp`). `writeTextureManifest`
     and `worldfile::write` used to `fopen("wb")` in place (an interrupted
     write truncated a tracked file), and the fixed `path + ".tmp"` let two
     processes (app + vf_mcp) rename each other's half-written temp. The
     `world_all.json` generators in `tests/test_world.cpp` /
     `tests/test_authoring.cpp` use the same temp+rename now. Never add an
     in-place writer.
  5. **vf_mcp layer arguments are confined to the scenery**
     (`Server::safeLayerRel`: no absolute path, no `..`, no backslash), and
     `restore_snapshot` only accepts a `<layer>.vxw.snap-<n>.bak` sibling of
     the layer it restores. Before, a name missing from the manifest was
     joined raw onto `scenery::root()`.
  Do **not** make the default overlay path per-process: the interactive app
  is one long-lived process, so a PID-scoped default would discard a user's
  edits on restart — the one consumer who wants persistence.
- The default scenery's `heightmap.png`, `landscape.vxw` and `world.json` are baked by
  `heightmap_gen`, which now emits **only the terrain shell** (`landscape.vxw`)
  plus the preserved highest-priority `ai_edits.vxw`; object layers are
  runtime-authored with `vf_mcp` (write_object/add_*). The manifest writer
  preserves foreign entries whose `.vxw` still exists on disk, so a regen keeps
  the authored scene (`hamlet_*`) instead of dropping it. `writeManifest` also
  preserves every top-level key it does not own (notably the `textures`
  table), so a vf_mcp layer edit can never silently unbind the atlas. The old baked object
  sweeps (cabin/forest/orchard/dock/scatter) and their analytic `common.hpp`
  shapes are gone from the baker (the analytics remain only as test fixtures).
- **Material textures live in `assets/textures/`** as PNG/JPG and are bound
  per material by the `world.json` "textures" table. **A material is the unit
  of texture binding**, and a TEXTURED material ignores a record's colour — so
  a new surface look needs a new material, not a new record colour (see the
  `fleece` note below). The shipped set is
  downloaded from ambientCG (CC0) by `tools/fetch_textures.py`, which
  **mean-matches every photo to the material's palette colour** so the scene
  keeps its identity; `tools/gen_textures.py` (`ninja -C build vf_textures`)
  writes an offline fallback set as `proc_*.png`. Swap anything in the
  in-app **Textures** section (rail `TX`): it rescans the folder, writes
  only the `textures` key back to `world.json` and re-uploads the atlas
  (see "Photo textures" below). **Dropped-in art must be conformant** —
  seamless, albedo-only (no baked sun/AO), no corner watermark, on-palette:
  gate with `tools/check_texture.py`, repair with
  `tools/prepare_texture.py` (strip stamp → flatten → seamless). A raw photo
  or AI generation almost always fails at least one (measured: 1 of 13 AI
  candidates passed raw, 10 after repair). See
  `.opencode/wiki/concepts/texture-conformance.md`.
- **Material 21 is `fleece`** (a warm cream, matte), added for the micro-voxel
  alpaca so a fur texture could be bound WITHOUT changing the plaster vase
  (they used to share mat 20). Appending it is safe: `kPaletteN` 21 → 22, the
  GLSL `kPalette`/`kMatRefl`/`matTex` sizes and the atlas `kLayers` all move
  together, and every existing material keeps its index. The alpaca's
  eyes/muzzle/hooves deliberately ride existing materials (4 rock, 19 thatch)
  so they do not turn furry. The fur's `scale` is **0.2 m/tile** — fleece
  clumps are centimetres, not metres — and `tools/gen_textures.py`'s TARGETS
  gained `fleece: (237, 227, 207)` so `check_texture.py --material fleece`
  can validate a drop-in.
- **Runtime truth = records.** `LayeredWorld` merges enabled layers
  (first-wins-a-cell), builds `VoxelField`, and synthesizes the SVO.
  `reloadIfChanged()` polls mtimes every ~0.5 s; GUI toggles reload instantly.
- **Default world = lakeside hamlet** (runtime-authored): world.json ships
  `landscape` plus the `hamlet_*` object layers (hall, tower, pier, boat, well,
  market, garden, pines, props, reeds, reeds_far) built with
  `vf_mcp write_object`; layers are
  opt-out via the sidebar's **World** section (rail `WL`; a plain .vxw file
  list). Toggling
  triggers an incremental rebuild and refreshes SVO + terrain texture + shadow
  volume together (`applyWorldReload`). Content tests generate their own
  all-enabled manifest (`world_all.json`) from the current scenery's `*.vxw`, so new layers
  join the test world automatically.
  **Keep-out rule**: `tests/live_edit_check.py` carves at world (0.05, 2.05)
  and (0.05, 3.05) and asserts the newly-exposed water matches open water
  within 12/255 per channel — do not place scenery in world x −3…3, z −1…6
  (the reed layers exclude it; reeds there shifted the carved-water mean 22
  codes in blue and failed the guard).
- **Layer files hold absolute lattice coords; enabling shows the object where
  it was baked.** To place a copy at the picked anchor, use the per-layer
  "Import" button (or `EditableWorld::importLayer(path, anchor)`): it
  translates the layer's records so their bottom-center lands on the selection
  and appends only that object to `ai_edits.vxw`. The `pos`/`rot`/`rotX`/`rotZ`
  manifest fields are **applied at runtime**: `transformRecords()` composites
  `Ry(rot)·Rx(rotX)·Rz(rotZ)` about the layer's bottom-center; enabling shows
  the object at its placed orientation (zero = bake-time identity).
- **STL/OBJ authoring is available in the GUI** via the sidebar's **Mesh**
  section (rail `IM`). It scans `assets/models/`, accepts a typed path, and
  exposes fit/scale, source-axis/winding, material, solid/shell, and lattice
  anchor options. Replacing an existing layer writes only its `.vxw`; the
  manifest pose/orientation is preserved. `VF_TEST_MESH_IMPORT` exercises the
  same `App::importMeshFromGui()` path headlessly. The offline equivalent is
  `vf_mesh2vox`; the current hamlet cabin was reimported from
  `assets/models/Forrest_Hunting_Cabin.stl` with its existing
  `pos=[0,1.65,0]`, `rot=-113`, `rotX=-89.8`, `rotZ=-63` unchanged.
- Don't hand-edit derived `.vxw`; edit terrain in
  `tools/heightmap_gen.cpp:terrainHeightAt()`, then `ninja -C build world`.
  Object content goes through the `voxel-object` skill / `vf_mcp`
  (`write_object`, `add_*`) — data-only, no recompile.
- `ai_edits.vxw` (inside the active scenery) is the live layer for chat/MCP edits; `vf_mcp`
  appends + saves immediately.

## Run
- `./build/voxelforge` — reference cam `1.0,2.0,1.5 → 5.3,1.0,11.3` (house.jpeg view), sun `34°/238°`.
- Keys: `WASD/QE` move, `RMB+mouse` look, `Ctrl+LMB` pick anchor,
  `Shift`/`Ctrl` fly 3.5x faster / 4x slower (the base speed is the Render
  panel's **Speed** slider - the wheel does NOT change it),
  `F` toggles splats/SVO renderer, `N` toggles TAA (off by default; headless
  never ran it), `[`/`]` shrink/grow splat disks. The window close button quits; `Esc` is reserved and does not exit.
  `B` toggles texture detail normals (render-flag bit 7, default on), `G`/`H` toggle SSR/SSAO,
  `J` volumetric fog (opt-in, see below). Enclosed-space sky occlusion
  (render-flag bit 8) has no key — it is on by default and `VF_RENDER_FLAGS=255`
  turns it off; see "Enclosed-space shading + light sources" below.
  **Terrain surfel interpolation** (render-flag **bit 9**, default OFF,
  `VF_RENDER_FLAGS=1023` turns it on): shade a terrain fragment with the
  CONTINUOUS heightfield normal instead of the surfel's own, gated
  geometrically (the fragment agrees with the height texture at its xz, and
  the surfel's own normal agrees with the heightfield's, so a grass card or
  a fallen log is never flattened into the ground). Measured neutral on the
  hamlet and it costs eight texel fetches per terrain fragment, so it ships
  off. Its companion, the terrain surfel sitting ON the heightfield surface
  with the analytic normal applied after the neighbour smoothing
  (`SurfelParams::terrainAnalytic`, default ON, `VF_TERRAIN_ANALYTIC=0` to
  restore), IS on: see `.opencode/wiki/concepts/terrain-surfel-interpolation.md`
  for the measurement that says the splat SIZE is not the lever here.
  **Edit brush hotkeys**: `Tab` is the ONLY View/Edit switch (the plain
  arm/disarm toggle, both directions). Edit modes (Carve/Add/Delete/Paint/
  Smooth/Rotate/Move) are selected in the sidebar only — the C/A/D/S/M keys
  are movement keys (A/D/S strafe/fly) and are no longer bound to mode
  switching, so they never interfere with flying. Rotate has no hotkey either.
  `+`/`-` change the width by one voxel and `Shift`+`+`/`-` the depth (Smooth
  strength) — those already existed and act only while armed; disarmed, `+`/`-`
  are exposure. **Bind these by keycap, not by position**: GLFW reports physical
  X positions, so on a German layout the `+` key is `GLFW_KEY_RIGHT_BRACKET`
  (which also grows splat disks) and `-` is `GLFW_KEY_SLASH` (unbound) — the old
  position-based test silently did nothing for the keys a German user actually
  presses. `keyShowsChar()` in run_hotkeys.cpp asks the layout via
  `glfwGetKeyName`, the numpad stays positional, and the splat-radius handler
  yields its `]`-position grow to the brush while editing when that key shows
  `+`. Do NOT use `io.InputQueueCharacters` for this: ImGui fills it from its
  event queue during `NewFrame()`, which runs in the *render* step — after
  `handleHotkeys` — so it is always empty there.
- **A focused text field owns the keyboard**: while any ImGui text box has the
  cursor (chat composer, World layer filter, Mesh path/anchor/fit, Render sun
  time), `WASD/QE`, the RMB look, `Ctrl+LMB`, every render-flag/tool/sidebar
  hotkey and the brush stamp are inert; the click that dismisses the field does
  not carve with it. Sliders (`DragFloat`/`DragInt`) are exempt. See
  `.opencode/wiki/concepts/textbox-input-gate.md`.
  **`W/A/S/D/Q/E` always move the camera, in every edit-tool state.** While
  armed, A/D/S are therefore dual-purpose: the mode is picked on the *edge*
  (one action per press) while flying is level-triggered (continuous while
  held), so holding A strafes and selects Add once. Do not "fix" this by
  yielding the keys to the brush while armed — that was tried
  (`Camera::moveKeysYieldsToBrush`) and reverted, because flying is how you
  aim the brush in the first place.
  Mode keys go through `App::chooseEditMode`, the single implementation shared
  with the sidebar's mode buttons — a bare `m_editBrush` write from the hotkeys
  would silently discard a staged rotate/move that the panel would have refused.
  Rotate has no hotkey: it needs a selected layer first, and a key that
  silently no-ops is worse than no key. `App::drawHotkeyBar` renders the current
  set at the bottom of the screen on a dark plate.
  **Bounding-box selection** (scopes the brush): with the tool armed,
  **Shift+LMB drag** defines a world-space lattice box — the pressed cell is
  the anchor, the cell under the cursor the opposite corner — drawn as a
  wireframe by the post pass (bit-16 gated, like the other outlines). While a
  box is active every Carve/Add/Delete/Paint/Smooth stamp only touches cells
  inside it (`App::applyEditLive` clamps the cell set; the hover tint clips to
  the same cells through `BrushUBO` `bBoxLo`/`bBoxHi`, so the preview can
  never promise cells the box would drop), and a stamp entirely outside does
  nothing at all — no store patch, no stroke, no undo step. Release reports
  the contents (solid cells, object-owned cells, splats via the shared
  `buildChunkSurfelsRange`) to the log and the Edit section. **X** clears the
  box (also the section's **Clear box** button). Rotate/Move ignore the box —
  they act on a layer owner, not on cells. The math lives in
  `src/voxel/box_select.hpp` (unit-pinned), the wiring in
  `src/app/edit/box_select.cpp`.
  **Rotate** is selected from the toolbox or the World Layers **Activate
  trackball** action. A plain LMB click on an object then activates that exact
  owner; ownership comes from the picked `VoxelField` cell and stable 8-bit
  layer ID, never an AABB. The visible trackball is centered on the placed AABB
  centre and sized from its projected bounds. Press-drag its outer/local-Y,
  wide/local-X, or tall/local-Z ring; a click on the object itself never
  starts a rotation. Release stages the pose; use the Edit section's
  **Apply rotation** button to persist it (or **Cancel** to discard it), and
  note the sidebar **footer** announces a staged transform from every section.
  The object remains activated after staging and after Apply. Ring
  hits are tested before ImGui capture and the whole sidebar is
  input-blocked (`ImGuiWindowFlags_NoInputs`) while the pointer is on a ring —
  and faded to 0.30 alpha during a drag — so the gizmo stays usable over the
  panel.
  The ring drag is **live** and composes on the object's own local X/Y/Z axes;
  forward splats, GPU cull, and tile bin/render apply the same selected-owner
  transform about the exact canonical
  bottom-center pivot + manifest position (bind 14 `RotUBO`; tile binding 24).
  Move mode uses the same selected-owner translation lane for a staged axis
  drag; Apply move persists `pos` only after release.
  The preview maps the current absolute pose with `Rnew * transpose(Rold)`, so
  it matches the committed `Ry(rot)·Rx(rotX)·Rz(rotZ)` pose. Camera movement
  is applied before picking, gizmo projection, and render-push construction so
  the ring cannot lag a moving view. No surfel
  rebuild, world reload, terrain, water, other layers, or source-chunk culling
  occurs during the drag. On release the accumulated yaw/pitch/roll is staged
  but not written; Apply writes it to `world.json`, and the final preview stays
  active until the rebuild lands. **Move** mode grabs the exact picked owner,
  constrains dragging to the selected world X/Y/Z axis (the scene shows all
  three colored handles), and likewise stages `pos` until its own Apply button.
  `VF_TEST_ROTATE_LIVE="yaw,pitch,roll"` is preview-only and must never
  commit; `VF_TEST_ROTATE` exercises the commit/rebuild path. Both use
  `VF_ROTATE_LAYER=<file>`. `VF_TEST_MOVE_LIVE="dx,dy,dz[,layer]"` is the
  preview-only translation diagnostic and never writes the manifest.
  `VF_TEST_TRACKBALL_PROBE=1` is a headless diagnostic used by
  `visual_check.py` to verify the independently projected bounds centre/radius
  and yaw/pitch/roll ring hit classes without changing the manifest.
  **Placement** — the searchable World section of the sidebar exposes per-layer
  `x/y/z`, yaw, pitch, and roll fields. `transformRecords()` rotates about the
  layer's authored bottom-center and then applies `pos`; the placement hash
  folds all three angles into incremental dirty tracking
  (`parseAndComputeDirty`). Angles are degrees and may use any range.
- **GUI = one docked left sidebar, no floating windows.** `drawSidebar()`
  creates a single `Voxelforge##Sidebar` window (`NoMove|NoResize|NoCollapse|
  NoSavedSettings`; native resize is disabled because position/size are forced
  with `ImGuiCond_Always`, so a stale `imgui.ini` cannot displace it) holding
  three parts: a 46 px **icon rail** (six **vector icons drawn with
  `ImDrawList`** — chisel / layers / sun / swatch / cube / bubble — because
  the default ImGui font has no icon glyphs, and a 2-letter code like "ED" had
  to be decoded; the active section is a filled pill + accent glyph + accent
  underline, and the armed brush is a separate dot on the Edit glyph), a
  content pane showing one `Panel` section at a time, and a fixed 52 px
  **status footer**. The idle
  window is fully opaque; square, borderless child surfaces match the dock
  background, so no scene bleed or top/bottom inset bands remain. A custom
  8 px right-edge grip resizes it horizontally; double-click restores the
  responsive default, and the frame loop gives the grip priority over
  scene/ring input. It is an
  *overlay*: the render stays full-window and picking still runs camera→cursor,
  so the sidebar only costs screen area. Sections:
  `drawPanelEdit/World/Render/Textures/Mesh/AI`.
  **The sidebar's visual language lives in `ui/ui_types.hpp` (tokens) and
  `ui/ui_primitives.{hpp,cpp}` (widgets) — build new UI out of those, not
  ad-hoc ImGui calls.** The vocabulary: a `paneBand` header naming the
  section + its shortcut; `groupHeader(id, title, defaultOpen, badge)`
  collapsible groups (the badge keeps a closed group informative); `keyValue`
  for readouts (label left, value right); `hintLine` for the one line that
  says what a control does; `statusPill` for state words. The accent is
  reserved for STATE — active, armed, on — and never used for a label.
  `Ctrl+B` collapses it to the rail alone (`Tab` used to, and now toggles the
  edit mode instead); `Ctrl+1..6` jump to a section (bare
  `1..5` remain the render-flag toggles, and the `edge()` latch gives the
  Ctrl path the edge on exactly the frames the bare loop must ignore).
  `ChatUi::drawPanel` renders the chat body into the AI pane — the chat has no
  window, position, or visibility state of its own. `m_editActive` is
  tool-armed state, *not* a window flag: it gates LMB stamping in the frame
  loop, `Tab` also switches the rail to Edit, and an accent bar marks the armed
  rail button (the same gate: while a text field owns the keyboard
  `m_editActive` never changes). A staged rotation/move is announced in the footer from every
  section (it is a pending `world.json` write). Keep widget widths relative
  (`-1.0f`) or ≤ pane width; the default pane is ≈300 px wide (the full
  sidebar is 334 px at 960×540) and the user can drag it wider or narrower.
  See `.opencode/wiki/entities/hud-sidebar.md`.
- Headless: `--scenery NAME` selects the scenery for one launch (no pointer
  write); `VF_SCENERY=<name|path>` does the same for any process (gates set
  it; unit tests pin it to the default). `--selftest`, `--smoke N`, `--shot out.ppm --cam …`,
  `--probe X Y Z`, `--sun <elev> <azim>`, `--animtime <s>`, `--width/--height`,
  `--mode splat|svo` (default `splat`; SVO is the pixel reference).
- Splat perf knobs (all env, default tuned): `VF_LOD=0` disables the baked
  merged-terrain LOD rings (surfelize 2x2x2 / 4x4x4, draw-time selection
  `VF_LOD1`/`VF_LOD2` = 20/60 m, material-split blocks keep shore/rock
  boundaries readable; `VF_LOD_SPLIT=0` restores the single-majority disk;
  objects ride along unmerged — trees must
  never vanish), `VF_NO_GPU_CULL=1` disables the GPU per-surfel
  cull pre-pass (compute compaction + GPU-written indirect counts;
  bit-exact), `VF_NO_OCCL=1` disables the Hi-Z occlusion pyramid + GPU
  occlusion cull (~3 ms overhead at 720p; saves fragments when objects
  occlude the background). The depth prepass itself always runs: it is the
  opaque/water depth-resolve reference the base and band passes test
  against. `VF_SPLAT_DIRECT`/`VF_NO_INDIRECT_BARRIER` legacy A/B paths.
- **Only one-voxel-thick sticks are face squares; everything else is splats**
  (`isExactFaceCell`, `surfelize.cpp`, shared by bake and store path). A stick
  cell is a non-foliage object cell whose cross-section along some lattice axis
  is one voxel or two side by side (diagonal contacts count, so stepped roofs
  and slanted walls are sheets) and stays that thin one cell further on; a
  one-thick joint touching a stick joins it. Such a cell emits one surfel per
  exposed face, flagged `mat_ao.x = material + 0.375`. Both splat backends draw
  exactly that voxel square, opaque (no kernel, edge window, radius scale or
  lone fade), and write G-buffer hit type 1.25 so the 3DGS rim fade leaves it
  alone. Do not widen the rule to sheets or to 2-3 thick rods: both were tried
  (2026-11-29) and turned the barn's ceilings and stairs into voxels, which the
  user rejected.
  In 3DGS mode (`SurfelParams::gaussianSticks`, `--mode 3dgs`) the same cells
  emit long splats along the stick instead (`makeStickSplat`: tangent from
  `stickDirectionAt`, lone level 1, wider and opaque where the face goes on
  sideways); `--mode hybrid` is the soft-rim renderer with the squares. A mode
  change that needs the other bake goes through `App::setRenderMode`, never a
  bare `m_renderMode =`.
  `VF_THIN_FACES=0` restores disks for an A/B. A face-expanded neighbour is
  never part of normal smoothing (its key holds a face, not the cell's
  direction), and both paths give non-exact face entries the thin footprint.
- **Only true corners take the full edge shrink** (`sharpCornerAt`): a corner
  is an opaque object cell with three open faces (`EdgeInfo::cornerCount`). It
  shrinks by `edgeShrink` (app default 0.45, radius 0.077 m), a long thin
  footprint on it included. A plain edge (two open sides) stops at
  `kEdgeShrinkLimit` 0.25 (0.105 m) and its thin footprint is left alone, so
  above 0.25 the slider changes corners only. A corner on a stair step (the next
  step touches diagonally) or between faces exactly two voxels wide stops at
  0.25 too: measured 2026-11-29, 0.45 on steps and two-wide faces showed sky
  through the barn roof (1760 px in one view) and slits down wall beams. Edges
  were shrunk by 0.45 for one revision the same day; the user wants corners
  only. Terrain and foliage are unchanged.
- Splat kernel knobs: `VF_ANISO=0` disables the anisotropic footprint bake
  (disks stretch up to 1.6x along the local crease; store path shares the rule),
  `VF_EDGE_SHRINK=0..1` tightens only opaque object parents with two
  non-opposite exposed lattice faces (edges up to 0.25, see above); normal disagreement never shrinks object
  coverage. `VF_EDGE_FILL=0` disables the derived small tangent-aligned crease
  bridges (GUI: **Rendering → Interpolate crease splats**, default **off** —
  turning them off is a coverage/complexity trade, not a free one: ~0.6
  L2/code at the house view, ~1.2 % of pixels move by >12 while mean luma and
  coverage stay flat, and 0.54 L2 / 1.14 % at a cabin-corner-post close-up —
  those posts are 2–3 cells across, so the shrink opens a real hole and the
  bridge is load-bearing). `VF_CORNER_FILL=0` disables the corner caps
  (**Rendering → Fill corner splats**, default **off** — a genuine no-op on
  the hamlet: ~557 caps among ~3.4 M surfels, ON-vs-OFF inside the rerun noise
  floor, though the guard itself is live: a thin rod emits 8 caps). **Gate
  caveat**: turning bridges off silently blinded
  `check_object_undo_surgical`'s `after[1] > 200` bound (the app now emits 0
  bridges, so the run split reads 11002+0 vs 11008+0 and that message can no
  longer appear) — the undo-margin defect is untouched, only the failure *count*
  fell from 5 to 4. Never read a shrink in failure count as a fix. The
  chunk layout is `[base | edge bridges]`: bridges stay in
  the always-on opaque range, add no draw call, and carry no extra shadow/AO
  march (GUI: **Sharp-edge fit**, default 0.45; changes trigger a world/surfel
  rebuild). `VF_LOD_SPLIT=0` restores the
  single-majority LOD disk,
  `VF_SPLAT_SIGMA` (Gaussian variance in normalized
  disk units, default 0.5), `VF_SPLAT_OPACITY` (centre alpha, default 0.9),
  `VF_SPLAT_DEPTH_TOL` (depth-resolve band in NDC depth units, default
  0.002 ≈ 10 cm; applied per frame as a dynamic rasterizer depth bias),
  `VF_SPLAT_EXTENT` (quad half-size), `VF_SPLAT_RADIUS`.
- Live edit: the sidebar's **Edit** section (`Tab` arms the tool) has seven brush
  modes — **Carve** (depth-limited cylinder scoop along the surface normal),
  **Add** (grow the surface out along the surface normal: the brush footprint
  disk is extruded `depth` and closed by a fillet of `min(radius, depth)/2`, so
  clicking a wall thickens it over its whole footprint and only rounds the
  outer edge — `makeDome`, and its loop bounds must project the reach on
  `axisDir`, never on world Y: the old world-Y bound clipped the footprint to
  `y >= base.y`, so a wall stamp covered nothing below the pick (0 of 4612
  cells measured) and read as a bulge), **Delete** (clear every cell in the
  brush ball), **Paint**
  (recolour the brush ball with the panel's Material combo), **Smooth**
  (`ChunkStore::makeSmoothEdits`: flattens the selection to ONE plane fitted
  from the mean normal of the selected surface plus a read-only ring of
  surrounding voxels, anchored at their centroid. The App fits it from the
  rendered surfels for precision (continuous positions and baked smoothed
  normals); the store fits the voxel equivalent when no surfels are available.
  Each surface point moves toward that plane by strength × radial falloff,
  capped at 4 cells/stamp; terrain picks protect object-owned columns, object
  picks move one contiguous Clear/Set span along the picked face axis. A short
  grounded bump collapses onto the surrounding level and a notch fills; fills
  are always object-owned, terrain is never converted), **Rotate**
  (click an object to activate its bounds-centered trackball, then click-drag
  a yaw/pitch/roll ring; release stages and **Apply** commits), and **Move**
  (grab the exact owner and drag along the selected X/Y/Z axis; release stages
  and **Apply** commits) — plus a per-mode/size/perf readout and a "Clear live
  edits" button (drops

  `runtime_edits.vxw`).
- **The brush is sized in voxels, and 1 voxel is the per-voxel sculpt mode.**
  The sidebar's **Width** is a `DragInt` in voxels (1..120, i.e. 0.1..12 m;
  `App::brushVoxels/setBrushVoxels/quantiseBrush` keep `m_editDiameter` on the
  lattice, and every `VF_EDIT_DIAM`/`VF_EDIT_DEPTH` override runs
  `quantiseBrush()`, so `VF_EDIT_DIAM=0.1` is exactly 1 voxel). `+`/`-` step the
  width by one voxel, `Shift`+`+`/`-` the depth. At **1 voxel** with
  **Add**/**Carve** the stamp bypasses the volume rasterizers entirely and
  emits exactly one cell (`EditableWorld::makeSingleVoxel`): Carve removes the
  voxel under the cursor, Add places the one just outside the surface along
  the normal's dominant axis (the pick always lands on solid material, so
  adding the picked cell would be a no-op) — a single-axis step, never
  `round(n / VOXEL)`, which a smoothed corner normal would send 7 cells off
  target. The Depth slider is disabled at 1 voxel. The old 0.1 m radius clamp
  silently made even a "1 voxel" brush 3 cells across, and a 1-voxel volume
  would still take the neighbour along the normal (measured: 2 cells for Add,
  4 for Carve — the guard is `check_per_voxel` in `tests/live_edit_check.py`,
  which asserts the stamp log says exactly `1 cells`). **Delete/Paint need no
  special case**: `makeSphere(r=0.05)` already emits exactly 1 cell (and 4 at
  r=0.1), so 1 voxel reads the same in every mode.
- **The hover highlight is the per-voxel target.** The post pass draws a
  voxel-sized outline (`±0.62` voxel, edge band 0.10) from `uSel`/`uHover`
  under render flag bit 4 (default on, key `4`). The hover branch used to be
  centred on `uSel.xyz` instead of `uHover.xyz`, so with nothing selected the
  outline landed on the world origin (invisible) and with a selection it
  outlined the wrong cell. Keep the two feeds separate.
- **Every stamp patches the live store** (there is no
  bake/record path any more; the legacy `carve_edits.vxw`/`raise_edits.vxw`
  layers are read-only leftovers). The water is **one fixed-level plane**
  (`WATER_LEVEL = -0.9`) subdivided into a world-wide 0.2 m grid of coplanar
  surfels (`buildWaterSurfels`): the splat shader intersects the analytic plane
  per fragment and shades it identically, the grid is pure coverage, and the
  depth test against the opaque prepass hides the cells over dry land/objects.
  So a dig below the level is water with no per-column bookkeeping (no flood
  machinery); the SVO plane is analytic the same way. Water **caustics**
  (`causticAt()` in `common_base.glsl`, both backends) are composited at the
  surface, not the bed: the absorption alpha (`clamp(0.35 + depth*0.9, 0,
  0.97)`) hides the bed past ~0.7 m, so bed-only caustics were invisible even
  at 10x strength. What must stay in sync is
  the *height texture* the water shading reads for the bed (shore foam,
  absorption, the reflected-bed march): `App::patchHeightTexture` re-derives
  the edited columns from the runtime store and re-uploads that sub-rect after
  every stamp / overlay restore — stale, the channel water shaded as thin
  foam-washed land instead of water. The Carve scoop reaches
  `EditableWorld::kCarveTopMargin` (0.2 m) above the picked cell and keeps
  boundary cells (`d > VOXEL*1e-3`): a flat cap left a one-cell roof over the
  ±1 cell of relief around the pick — and `glm::rotation(up, -up)` is
  degenerate, so an exact `d > 0` test dropped half the base-plane layer (a
  channel dug that way stayed roofed). In the splat backend, hovering
  with the tool active **tints the affected splats** (the exact brush volume:
  the carve cylinder or the delete/paint ball) so the LMB result is visible
  first — bind 13 `BrushUBO` (`SplatPass::setBrush`), tested against the surfel
  *centre* (per-splat, matching the CPU rasterizer's cell set) plus a 0.06 m
  skin; water-plane splats are skipped at the tint site (the plane is one fixed
  level a carve exposes instead of removing); the **Add** preview tints the
  growth's footprint green (the volume is the exact extruded disk + fillet
  `makeDome` emits — brush radius in `bVolume.w`, growth depth as a negative
  `bAxis.w`, the skin folded into both — so the tinted splats are the surface
  the growth buries; the new shell has no splats yet); debug view
  `VF_SPLAT_DEBUG=15` shows the volume directly.
  `Undo` (panel button / Ctrl+Z) reverts the **last stroke**: every stamp
  records each touched cell's pre-edit state (first occurrence per cell wins) in
  a per-stroke map, and stroke end (mouse release / `finishStroke`) pushes it as
  one step (bounded 250k cells, 32 steps; an oversized stroke is dropped rather
  than partially undoed). Undo replays those cells as Clear/Set edits through
  the same store→GPU path a stamp uses (`App::commitStoreEdits`) and re-queues
  the overlay. `Clear live edits` drops every runtime edit + the overlay file
  in place: it flushes the overlay writer (a pending save could resurrect the
  file), re-adopts the store from the baked pools
  (`LayeredWorld::invalidateStore`) and re-seeds the touched chunks' surfels,
  SVO pools and height-texture columns, then requests a full world reload so
  the baked LOD/normals come back (the in-place revert lands in the same frame,
  the reload follows). Overlay path is overridable for tests
  (`VF_OVERLAY_PATH`). LMB **paints**: holding
  the button keeps stamping along
  the cursor (spacing = ¼ brush diameter) and the result appears in the same
  frame. Each stamp applies cells to the runtime `ChunkStore`, rebuilds only
  the edited block region, refreshes per-chunk surfel caches (`LiveEditor`)
  and patches the GPU buffers (`SplatPass::patchChunkSurfels`,
  `SvoPass::patchChunk`) — no `.vxw` write, no world reload, and hover/anchors
  use `rayPickStore`. Steady-state stamp latency is ~5–25 ms (brush-sized,
  see `VF_TEST_STROKE`): a chunk's surfel cache is seeded from the GPU's
  current run (`SplatPass::readChunkSurfels`) instead of re-baking the whole
  chunk — the freshly seeded run is the *pre-edit* GPU state, so `stamp()`
  must refresh the edited AABB ±3 on top of it or the first stamp in a chunk
  patches the old surface back and looks like a no-op. On mouse release the
  stroke is **saved asynchronously** to `scenery/<name>/runtime_edits.vxw` (VXW v2
  store section, schema 3 = per-chunk edit AABB + texture tags) and restored at the next
  startup / world reload (GPU-seed + refresh the saved AABB, so the restored
  frame matches the session). Patched chunks keep their full run —
  `LiveEditor::chunkRun` regenerates it from the cached base run —
  while their LOD ring drops until the next full
  reload; `uHeight` is patched for the edited columns and the water plane is
  world-wide, so both follow a live edit. Headless hooks: `VF_TEST_EDIT="x,y,z,carve|add|delete|paint|smooth"` (one
  stamp), `VF_TEST_BRUSH="x,y,z,carve|delete|paint|smooth"` (activates the tool and
  renders only the hover preview, no edit), `VF_TEST_BOX="x0,y0,z0,x1,y1,z1"`
  (activates the bounding-box selection BEFORE `VF_TEST_EDIT`, so a shot can
  prove the scoping: an out-of-box stamp must come out pixel-identical to its
  own `VF_TEST_BRUSH` control), `VF_TEST_STROKE="x,y,z,steps[,mode]"`
  + `VF_TEST_STROKE_SAVE=1` (drag simulation + persistence),
  `VF_EDIT_DIAM`/`VF_EDIT_DEPTH` (brush size),
  `VF_SMOOTH_STRENGTH`/`VF_EDIT_STRENGTH` (Smooth relaxation, 0..1),
  `VF_LIVE_NOSPLAT=1` /
  `VF_LIVE_NOSVO=1` (skip one backend), `VF_SPLAT_NOWATER=1` (A/B: skip the
  water-plane draw so a test can prove a dug volume reads as water),
  `VF_TEST_UNDO=1` (close the pending stroke and undo it), `VF_TEST_CLEAR=1`
  (drop every runtime edit + the overlay), `VF_OVERLAY_PATH=<file>` (overlay
  read/write target; tests keep their edits out of `assets/`),
  `VF_NO_OVERLAY=1` (ignore
  `runtime_edits.vxw`; the test scripts set it so a session's painting cannot
  pollute the reference shots).
- Tile splat path (WIP, `VF_TILE=1`): compute-only pipeline
  `splat_tile_{bin,scan,base,render}.comp` — project+bin surfels into 16×16
  tiles via a (tile × entry) counts matrix, scan per-tile ranges
  (offsets/ends), convert counts to exclusive entry bases, fill the dup
  stream atomically (entry-private cursors, lane-0 ordered walk = exact
  forward submission order), and blend per pixel in registers with the
  same pure-Gaussian alpha + depth-resolve as the forward opaque pipe
  (a first loop mirrors the depth prepass, a second blends only the front
  surface band). Replaces the two forward raster passes. Status: renders
  the full scene; water bit-exact, opaque close in isolation, but the full
  composite still shows small per-component fp deltas through the blend
  chain. Perf NOT yet a win: 143 ms vs 57 ms forward geo at 720p hero
  (bin/fill 65 ms incl. two projection passes + contended atomics, render
  78 ms from full-tile per-pixel loops) — forward remains the default until
  parity is proven per scene (hero/corner/overview/house/water). The tile
  path quantizes depth to 1e-5 units internally; the forward resolve now
  uses the fixed-function gl_Position depth (no gl_FragDepth writes).
- GPU timestamp profiler: HUD "GPU ms" line + `VF_TRACE` log (`geo/post/fx/
  taa/tail`), 6 marks × 3 frame slots, readback after each slot's fence wait.
- `VF_TEST_FORCE_PRESENT_ERR="CODE[,CODE…]"` (a `VkResult` name or an int)
  drives the acquire/present result probe with **synthetic** results so its
  reporting has a positive firing test — device-lost/out-of-host-memory log at
  error, everything else at warning, **once per distinct code** (repeat a code
  in the list to see the latch work). It reports through the logger only and
  never touches the real present. It is called from the **headless** frame body
  as well as after the real present, because a headless render never acquires
  or presents the swapchain (it submits, then reads back offscreen) — a hook
  placed only beside `vkQueuePresentKHR` is unreachable from every test.
  Gated: `visual_check.py:check_present_probe`.
- Chat backend: Ollama defaults or any OpenAI-compatible server via
  `VF_LLM_URL=http://host:8080/v1 VF_LLM_MODEL=… ./build/voxelforge`.
  MCP: `./build/vf_mcp` (stdio), registered in `.opencode/opencode.json`.
- Present quirk: default IMMEDIATE on NVIDIA+X11 (`VF_PRESENT=immediate|mailbox`),
  per-swapchain-image acquire semaphores (`App::m_acquireSems`, created in
  `App::ensureAcquireSemaphores()`, consumed in
  `App::recordInteractiveFrame()` — all in `src/app/rhi/surface.cpp` and
  `src/app/frame/record_interactive.cpp`).
- **Collision = one oracle, two shapes.** `src/voxel/collision.{hpp,cpp}` is
  pure geometry (a 27-sample sphere sweep, half-radius substeps, axis sliding,
  embedded-start escape; a cylinder footprint), unit-pinned by
  `tests/test_collision.cpp`. The App binding
  (`src/app/world/collision.cpp`) reads the **LIVE `ChunkStore`** (terrain +
  objects + edits), not `VoxelField`, plus every micro field at its current
  transform — undo the staged Move, the behaviour, the staged rotation, then
  `worldOffset`; that order must match the renderer. The fly camera is a
  0.25 m sphere and `updateCamera` resolves its input DELTA only: spawn /
  `--cam` / `--shot` placement is never collided. `VF_NO_COLLIDE=1` disables
  it. A walking micro object is a **circumscribed** cylinder (the behaviour
  turns it about its base) that ignores terrain (it is ground-clamped to it)
  but blocks world `cell.obj` cells, other micro fields and water below
  `WATER_LEVEL + 0.01`; a blocked step is withdrawn and retried at
  `{1.2,-1.2,2.2,-2.2,3.0,-3.0}` rad, then grazes, and the body is lifted to
  the max terrain (the CPU mirror of the SHADED height texture, patched after
  every live stamp, so an added mound lifts it) under the footprint's four
  corners + 0.002 m (lift-only, so an authored platform height survives). The
  response lives in
  `App::updateMicroBehaviours`, not `MicroBehaviour` (a pure transform).
  `VF_TEST_COLLISION=1` drives the shipping paths headlessly and logs
  `PASS`/`FAIL` (600 walker steps; `VF_TEST_COLLISION_STEPS=N` overrides).
  Not covered: static placement/Move-Apply overlap, and a walker placed inside
  geometry grazes instead of escaping. See `.opencode/wiki/concepts/collision.md`.

## Tests & verification — group-only
- Build first with `ninja -C build`, then run only the focused group(s) that
  cover the changed files: `ninja -C build test-unit`, `test-app`, `test-surfel`,
  `test-store`, `test-world`, `test-live-edit`, `test-visual`, `test-effects`,
  `test-textures`, `test-fog`, `test-preview`, `test-micro`, `test-game`, or `test-smoke`
  (`test-fast` is an alias).
  **Never run bare `ctest --test-dir build` or an all-tests target.** All CTest
  entries are guarded by `tests/group_gate.py`; without an explicitly enabled
  group they return CTest's skip code.
- **`test-micro` is the micro-voxel overlay's gate** (`tests/micro_check.py`,
  also labelled `visual`): the objects are visible, their material is BRIGHT
  and NEUTRAL (the bug's signature was a near-black slightly-green object —
  the air filler's albedo with the grass material), the silhouette is not a
  filled rectangle (the "hits the bounding box" failure produced a 67×67 px
  SQUARE, which a mean colour cannot see), one micro object shadows another,
  the world view is pixel-identical with the micro layers on and off, and the
  SVO backend draws them too. It does **not** cover the SDF's quantisation —
  that is pinned by `tests/test_micro.cpp`; the two are complementary.
- **`test-preview` is the narrow one.** Any change to the brush hover preview —
  `frame/run_brush_preview.cpp`, the BrushUBO feeds, `inBrushVolume` in
  `shaders/common_surfel.glsl`, the tint in `splat.frag`/`svo_raymarch.comp`, or
  the depth marker in `shaders/post.comp` — runs `test-preview`, not the whole
  `test-live-edit` matrix: `live_edit_check.py --only preview` renders its own
  baseline and checks the tint hue per mode, that the **Depth** slider moves the
  frame above the ~1.25% TAA noise floor, and that `--mode svo` shows the tint
  too. Add `test-live-edit` only when the change also touches stamping, undo,
  the store or the overlay. See `.opencode/wiki/concepts/brush-preview-visibility.md`.
- `test-app` covers the app's *pure leaf* logic — the gizmo screen maths
  (`ui/gizmo_math.*`), the command line (`cli/args.*`) and the sidebar
  vocabulary (`ui/ui_primitives.*`, `ui/ui_types.hpp`). Those were unreachable
  from a test while they shared a translation unit with `main()`; they are also
  inside `test-unit`, so the existing entry point still covers them.
- The bounding-box selection is verified by `live_edit_check.py --only box`
  (ctest `box_select_check`, labelled **live-edit AND preview**): a stamp
  fully outside the box must come out pixel-identical to its own
  `VF_TEST_BRUSH` control (that comparison pins the CPU clamp and the shader
  tint clip together), a stamp inside must move pixels, the contents report
  must count cells + surfels, and the wireframe must be visible. A box check
  whose baseline is a plain untouched render will fail on the hover
  outline/tint that `VF_TEST_EDIT` arms — pin the hover with `VF_TEST_BRUSH`
  in BOTH frames.
- Use the smallest relevant group: surfel/radius changes use `test-surfel`;
  ChunkStore/brush/live-patch changes use `test-store` or `test-live-edit`;
  camera/shader/scene changes use `test-visual`; SSAO, texture, and fog
  changes use their dedicated groups. Add a second group only when the change
  crosses those boundaries. `test-surfel`/`test-visual` include the GPU
  `--selftest` check.
- `./build/vf_tests --test-case="*world*"` is available for one doctest
  filter while iterating; it is not a substitute for selecting a group.
- `./build/vf_tests --test-case="chunk*"` — ChunkStore foundation suite
  (`tests/test_store.cpp`): adoption vs `VoxelField`, cell edits + rebuild,
  store-based per-chunk surfels following edits.
- `python3 tests/visual_check.py build/voxelforge` — hero/house/water shots;
  coverage 3–98.5 %, black-in-silhouette <5 %, blue sky probe. It also renders
  `VF_SPLAT_DEBUG=16` ownership masks before/after a synthetic cabin preview:
  selected owner green, other objects red, terrain/water blue; the selected
  mask must move while the other-object mask stays fixed. This pins
  selected-`.vxw` isolation independently of layer AABBs.
- `python3 tests/live_edit_check.py build/voxelforge` — renders the hero view
  untouched and with `VF_TEST_EDIT` (live store patch) in **both backends**
  (splat + `--mode svo`) for Add, plus the splat-only Delete/Paint store modes
  (the diff is geometry only; a separate
  check pins that a patched chunk keeps its full run), the
  carve/add hover tints (warm vs green), the **Depth** slider and the SVO
  preview (both new: `check_depth_sensitivity` demands the frame change by more
  than the ~1.25% TAA noise floor, and `check_svo_preview` demands `--mode svo`
  show the tint red-dominantly — it had no preview at all), and the water plane (a dug pit must
  read as water-plane pixels — A/B against `VF_SPLAT_NOWATER=1` — and a carved
  channel that reaches the river must match the open water's colour within
  12/255 per channel; no subtractive preview tints the water plane); undo and
  `VF_TEST_CLEAR` must remove live geometry again (regression: an emptied
  chunk's patch was skipped, so the removed material kept rendering — the frame
  centre's luma must return to the untouched value) and the cleared overlay
  file must be gone;
  asserts a visible but bounded pixel diff and sane edited-frame probes.
  **Known red on the shipped hamlet**, unchanged in class since 2026-10-03 and
  still red on 2026-10-09 after the crease-bridge default flip: 3×
  `object_smooth` (`edit too small`, `object pick did not run the surface-axis
  relaxation`, `object pick ran the terrain path`) + 1× `object undo`
  (`run split 11002+0 does not match the add-only split 11008+0`). Note that the
  old `object_undo` secondary — "`459` edge bridges for a one-voxel undo" —
  **stopped firing** when `edgeFill` defaulted OFF: it compares the run's
  `edges` term against a bound, and the app now emits 0, so the assertion is
  structurally dead. The undo-margin defect itself is untouched; only the failure
  *count* fell from 5 to 4. Never read a shrink in failure count as a fix.
- `python3 tests/fog_check.py build/voxelforge` — the three canonical shots ×
  both backends with `VF_VOLFOG` off/on, asserting the mean shift stays within
  −1..+12 %, **no new pixels below luma 20** (the old fixed-16 m march darkened
  ~42 % of the hero frame), distant dark geometry **lifts** (aerial
  perspective), and toward-sun in-scatter is ≥1.5× away (measured 4.2×).
- `python3 tests/texture_check.py build/voxelforge` — the atlas A/B (textured
  vs palette vs `VF_TEXTURES=0` bit-exactness) and the per-cell override.
- `./build/voxelforge --selftest --width 640 --height 360` — sky probe +
  coverage acceptance.
- `--probe X Y Z` reflects the live layered field (loads `world.json`).

## Architecture
- `src/voxel/voxel_field.{hpp,cpp}` — **the load-time geometry oracle**, built
  from merged records: terrain columns (top Y + material), object components
  flood-filled to solids with two-pass Dijkstra signed distance grids stored in
  a sparse hash; emits the GPU height texture (rg32f topY+mat), an object
  presence block mask, and the coarse r8_snorm object volume for shadows.
  `Sample::layer` carries the winning `.vxw` owner through object EDT/material
  propagation; terrain and live-added cells without a base owner use ID 0.
- `src/voxel/chunk_store.{hpp,cpp}` — **the runtime-explicit sparse voxel
  store** (M0–M3 of live editing): per-chunk cells with packed appearance +
  response, `Empty | Solid | Explicit` chunk states, sparse 8³ bricks plus
  solid boxes, cell-level `apply()` edits, chamfer SDF-band recompute and
  octree pool regeneration (`rebuildDirty`). **Rebuilds are region-limited**:
  the region is the edit AABB ± `kLiveBand` (12 cells), snapped to 8³ blocks,
  so a stamp re-materialises/re-derives only the affected blocks and copies
  untouched blocks verbatim (unit test pins localized == full rebuild).
  Adopted lazily from the resident pools by `LayeredWorld::store()`. Touched
  chunks are flagged `edited` and serialized by `OverlayWriter` into the VXW
  v2 store section (`scenery/<name>/runtime_edits.vxw`, temp+rename, debounced, not
  listed in world.json — the app loads it explicitly at startup/reload).
- `src/voxel/live_editor.{hpp,cpp}` — instant-feedback brush driver: applies
  edits, refreshes per-chunk surfel caches (`buildChunkSurfelsRange`, only
  the ±3-cell region is re-enumerated/re-shaded) and returns the updated runs
  for GPU patching. First touch of a chunk seeds its full run once.
- `src/voxel/chunk_index.hpp` — canonical z-major chunk indexing
  (`chunkIndexOf/…`), shared by the SVO, surfel and store paths (the surfel
  path used to be x-major; do not reintroduce a second convention).
- `src/voxel/layered_world.{hpp,cpp}` — manifest load/poll/priority merge,
  per-chunk SVO synthesis with resident `ChunkPool`s for incremental rebuilds,
  water-volume marking below `WATER_LEVEL=-0.9`. It also allocates stable
  non-zero 8-bit owner IDs for enabled object/scatter files (filename FNV
  preference, collision probe, retained across toggles/reloads), retains the
  exact file -> ID and placed-pivot maps, and tags each merged object cell with
  its winning layer.
- `src/voxel/editable_world.{hpp,cpp}` — `ai_edits.vxw` writer
  (box/cylinder/ellipsoid/stamp rasterizers, bottom-center anchor).
- `src/voxel/common.hpp` — constants (`WORLD=102.4`, `VOXEL=0.1`, `GRID_N=16`,
  `BRICK_N=8`, palette/material tables, spot constants) **and baker-side
  analytic shapes** (`houseAt/treesAt/…`, used by `heightmap_gen` sweeps and
  tests as authoring truth — NOT linked into the renderer path).
- `src/render/svo_pass.{hpp,cpp}` — SVO reference compute pipeline;
  `RaymarchPush` (128 B) lives here. The world SSBOs use **chunk-local
  handles**: `GpuWorld::chunkInfo` (uvec4 per chunk = nodeBase/childBase/
  brickBase, binding 11) is uploaded with the five world buffers, and
  `patchChunk()` re-uploads one chunk's rebuilt pool into reserved per-chunk
  regions (relocating/growing as needed) without touching other chunks.
  `splat_pass.{hpp,cpp}` — primary Gaussian-surfel raster backend (sky/opaque/
  water pipelines, chunk draws, frustum culling). The surfel buffer is
  **paged**: each chunk owns a slot run with reserved capacity
  (`m_chunkStart/Count/Cap`, LOD+water in a trailing region) so
  `patchChunkSurfels()` can update one chunk without touching the rest; a
  chunk that outgrows its slot relocates to the opaque free area (growing the
  buffer if needed). `taa_pass.*` resolve. `src/rhi/*` Vulkan + VMA.
- `src/voxel/surfelize.{hpp,cpp}` — CPU surfel extraction from the live
  `VoxelField` (one anisotropic parent per outer surface cell, plus optional
  small hard-edge crease bridges, mean face normal + smoothing, baked CPU
  sun-shadow/AO/bent normal, chunk bucketing + water grid); rebuilt on every
  world reload (`rebuildSurfels`). Full and store paths preserve `Sample::layer`
  into the surfel's packed owner metadata, including deterministic edge
  children. The store path adds `buildChunkSurfels`/`buildChunksSurfels`
  (the BAKE's normal pipeline — exposed-face mean, per-face expansion for
  thin/cancelling cells, face-neighbour smoothing — plus parallel shading) for
  live edits. It must never grow a normal rule of its own: a stamp re-derives
  the edit AABB ± margin, so a divergent rule re-aims untouched splats. See
  `.opencode/wiki/concepts/live-edit-surfel-parity.md`.
- `src/voxel/heightmap.{hpp,cpp}` — terrain source of truth: 16-bit grayscale
  PNG (`kHmSize=2048`, meters `[-8,24]`); bilinear `sample()` + `gradient()`.
- `src/voxel/worldfile.{hpp,cpp}` — VXW v1 binary reader/writer (header + SVO
  buffers + 16 B voxel records); used by `heightmap_gen` bake and `EditableWorld`.
- `src/voxel/picking.{hpp,cpp}` — `rayPick()` against the records-derived
  `VoxelField` for `Ctrl+LMB` selection. `PickHit::layer` is the exact winning
  owner from the picked cell and drives the editor/AI owner label; never infer
  selection from layer AABBs.
- `src/app/` — the application, one directory per subsystem; `src/app/app.hpp`
  is the root header and `src/app/frame/run.cpp` is the only file that knows
  the frame-loop order. The map is in the header comment of `app.hpp`: `cli/`
  (command line), `rhi/` (surface bring-up + the present probe), `world/`
  (layered world, terrain/objvol uploads, runtime-edit overlay, surfel stream),
  `textures/` (the atlas binding table), `edit/` (live-edit brush, rotate/move
  commit), `mesh/` (STL/OBJ import), `ui/` (the one docked sidebar, its six
  sections, the gizmo screen maths), `frame/` (startup, the frame loop and its
  slices, both recording paths, selftest, profiler). `main.cpp` is the entry
  point only. CMakeLists lists every `.cpp` explicitly — a new file that is not
  listed there does not build.
- `src/app/chat_ui.cpp`, `src/ai/*` — the in-app AI panel is now a thin client
  of a dedicated per-scenery OpenCode session (`opencode_client.*`, agent
  `.opencode/agents/voxelforge.md`); it has no local tool dispatcher. The
  panel supports whole-turn undo, agent screenshots in `workspace/screenshots/`
  and a persisted `uiFontScale` (default 2.0; ImGui atlas rebuild between
  frames, sidebar rail/footer/pane widths and AI panel heights scale with it).
  For driving the MCP server, use the `vf-mcp` skill (`.opencode/skills/vf-mcp/SKILL.md`). MCP
  server (`vf_mcp`: authoring — add_box/cylinder/ellipsoid/stamp, add_voxels,
  write_object, read_object, delete_object, import_mesh, clear_edits; inspection
  — list_layers, get_layer, inspect_layer, layer_stats, list_micro, list_materials,
  list_textures, list_models, list_lights, world_info, probe, probe_region, ground,
  inspect_rig;
  placement — set_layer_transform, set_layer_behaviour, set_pose, enable_layer,
  duplicate_layer, rename_layer, delete_layer; textures/lights — set_texture,
  add_light, remove_light, update_light; alter — recolor_layer (material/rgb/
  refl/rough **and per-cell tex atlas-slot override**); UI/render settings —
  get_ui, set_ui, set_sun, list_sceneries, set_scenery (world.json "ui" block
  hot-applied within ~1 s, field-diffed so a GUI drag is never snapped back);
  control — reload_world, render_shot, fur_stats). See the
  voxel-object skill for how to author arbitrary objects via these tools (the
  `.vxw` file is produced by `write_object`/`add_voxels`, never hand-written
  binary).
- `tools/heightmap_gen.cpp` — offline baker; classifies terrain materials
  against lattice geometry (`latSlope`) so baked materials match what the GPU
  renders. `tools/scene_slice.cpp` — ASCII cross-sections of the field.

## Game mode — `--game` (docs/game.md)
- Sound: `src/audio/mixer.*` is pure (tests render into buffers); the device
  is only a consumer. NEVER play audio while testing: run the game with
  `VF_NO_AUDIO=1` and check sound through script expectations or
  `VF_AUDIO_RECORD`. Which file plays where is `game.json` data. SAF's GPL
  modules stay off.
- `./play.sh` runs Castaway on LighthouseIsle. Rules are pure and unit-tested in
  `src/game/` (+ `src/audio/synth.cpp`), library `vf_game`; the engine binding is
  `src/app/game/`. `frame/run.cpp` calls `updateGame` INSTEAD of `updateCamera`,
  `processInput`, the brush preview and the hotkeys, so a new editor input path
  needs no game guard - but anything run outside that branch does.
- Everything scenery-specific is `scenery/<name>/game.json` (the data-only rule
  applies). Game props are run-only micro layers (`App::m_extraMicroLayers`),
  never `world.json` entries.
- **Game mode must not touch editor data**: terrain edits go to the save slot via
  `setOverlayPathOverride`, MCP intents are not consumed, and
  `tests/game_check.py` fails if any file in the scenery changes.
- Edits go through `commitStoreEdits` + `finishStroke` + `queueOverlaySave`
  (`App::gameCommit`). A world reload (new game; a clockless sun change) sets
  `m_game.reloadPending`, which holds the game until `applyWorldReload` has
  re-applied the overlay; nothing may be saved from the old store meanwhile.
- The day clock moves only `m_sunDir` (`gameApplyClock`); baked sun shadows stay
  those of the load.
- The torch is prepended to `App::m_baseLights` and uploaded to all four light
  consumers; set `m_baseLights`/`m_baseLightsSerial` wherever a derived light
  set is uploaded. Every light upload goes through `App::fillSceneLights`
  (`app/world/lamps.cpp`), which adds the micro objects' lamps.
- Lamps the game switches are world `regions` (emissive material swapped) and
  `machines` (a micro layer swapped for its dark file).
- Micro tracing must stay bounded: `microTrace` only marches the stretch of a
  ray that can touch a world's box, and far points skip bone maths. Marching
  every world from the camera cost 90 ms a frame with 25 objects.
- Water-volume cells must encode a distance of at least 1 (`layered_world.cpp`):
  0 reads as solid and the water marker (mat 9) then glows after a live edit.
- Gate: `ninja -C build test-game`. Moving props or buildings of the isle means
  updating the waypoints in `tests/game/castaway.script`.

## Micro-voxel objects — separate SVO worlds
- A high-detail object (a 30 cm vase at 5 mm) gets **its own lattice, its own
  SVO world and its own overlay pass**. The world lattice stays 0.1 m and is
  never subdivided. Pipeline: the scenery's `world.json` `role: "micro"` →
  `App::loadMicroObjects()` (`src/app/world/micro_objects.cpp`) → `MicroField`
  (dense fine lattice, `src/voxel/micro_field.*`) → `MicroWorld` (its own SVO,
  `src/voxel/micro_svo.*`) → `MicroSvoPass` (`src/render/micro_svo_pass.*`) →
  `shaders/micro_overlay.comp`. The world path never sees any of it: no
  `VoxelField`, no `ChunkStore`, no SVO pool, no live-edit overlay, and
  `layered_world.cpp` **refuses** to resample a finer-than-world layer onto
  the world lattice (a silent downsample was the old behaviour). Authoring
  tool: `tools/micro_voxel.cpp` (`vf_microvox`, lathe profiles) →
  `micro/<name>.vxw` (inside the active scenery).
- The overlay composites into the main backend's **existing** G-buffer
  (`hdr`/`gpos`/`gnorm`) and overwrites a pixel only where a micro surface is
  nearer — so the world/micro boundary is a distance comparison, and no depth
  attachment, water-pass edit or splat change is needed. With no micro layer
  loaded the pass is never dispatched (`empty()`), so the cost with the
  feature off is one branch.
- `shaders/micro_overlay.comp` **duplicates** the octree traversal instead of
  parameterising `common_svo.glsl`, so the 0.1 m path cannot regress because
  of an off-by-default feature (the codebase keeps bit-exact escape hatches
  for the same reason). The shared lighting terms still come from
  `common_base.glsl`, so a vase is lit like everything else.
- **The SDF encoding is the load-bearing part, and it is NOT the world's
  encoding.** The world stores the distance as an int8 count of whole voxels
  because its raymarcher is a DDA that tests the byte's SIGN (its hit is a
  cell). A micro field is consumed by a **sphere tracer** and needs a real
  distance:
  - the byte counts **eighth-voxels** (`kMicroSdfQuantum = 8`): whole-voxel
    truncation sends both the outermost solid cell (−0.5 voxel) and the
    adjacent air cell (+0.5) to 0, i.e. a flat-zero band across the surface;
  - the field lives in a **dense per-world array** (`MicroWorld::field`, one
    byte per cell), not in the bricks: a brick's trilinear stencil can only
    reach inside its own brick, so it must be clamped to the brick and the
    field then **jumps** at every brick boundary (+0.5 → −1.0 voxel in one
    step) with no zero crossing to bisect to. Dense is affordable because a
    micro object is small (the vase: 25×68×25 = 42 k cells = 42 KB);
  - the grid carries an **air margin** of 4 cells (`kMicroMarginCells`): the
    world AABB *is* the grid, and outside it the field falls back to the
    distance to the box, which is **zero on the box face** — so a trace that
    treats "within eps of the surface" as a hit converges onto the box and the
    object renders as **its own bounding box**. The hit test is "strictly
    inside" (`d < 0`);
  - the BFS walks **26 neighbours**, not 6: a Manhattan distance
    over-estimates the Euclidean one (up to √3), so a tracer stepping
    `0.85·d` could jump through a thin diagonal wall; the Chebyshev distance
    is never larger, so the step is conservative;
  - the out-of-grid filler carries a **conservative** distance (margin − 0.5
    voxels), not the maximum: the stencil reaches one cell past the sample
    point and a maximum-distance filler next to a real edge cell would
    explode the interpolated field into a tunnelling step.
  - **OUTSIDE the grid the field must return the TRUE distance to the grid
    box** (the shader's `microMapWorld` does exactly this, and the CPU's
    `MicroField::sampleSdf` must mirror it): a trilinear sampler that finds
    no cell in range returns **0**, and a sphere tracer that reads 0 **steps
    0**, so the march collapses to its minimum step and never arrives. That
    is not a hypothetical — it is why a micro object rendered perfectly and
    could not be clicked (measured 2026-10-21: 0 of 81 rays hit the alpaca
    from 15 m, while the AABB test passed on every one). The box *contains*
    the object, so the box distance is a lower bound on the object distance
    and `0.85 ×` it is a safe step.
  With the field right, the material lookup is a plain cell lookup: the cell
  **containing** the hit (`floor((p-mn)/cellSz)`), *not* the
  `trunc((p-mn)/cellSz - 0.5)` cell-**centre** convention the field stencil
  uses (at a face that lands on the air side — black albedo, grass material).
- **A micro object is SELECTABLE** (`pickMicroField` + `App::pickMicroObjects`):
  it is outside the world's store, so the pointer needs a pick of its own. It
  is named by its manifest file (`PickHit::microFile`), never by a world owner
  id. `m_hoverHit.voxel` must stay a **world-lattice** cell (the brush, the
  box selection and `describeSurfelsAt` index the world with it) — a micro
  cell index sends all of them to the wrong chunk. Headless check:
  `VF_TEST_MICRO_PICK=1` runs the app's own pick path toward every micro
  object and reports "N/N micro objects selectable" (no mouse involved).
- **Shadows are two-way and COARSE on both halves.** Micro objects self-shadow
  and shadow each other exactly, and they exchange shadows with the world
  through the coarse representations, never through each other's lattices:
  - **RECEIVE** — `worldShadow` in `micro_overlay.comp` marches `uHeight` (the
    terrain heightfield) + `uObjVol` (the 256³ coarse object volume), the two
    coarse world representations the micro shader already binds. Make the
    verdict **binary**: do NOT copy `softShadowSplat`'s `shadow += 0.5` per
    unoccluded tap, which returns **0.5 for a fully LIT point** (measured: the
    vase's mean luma 109 → 84 with no occluder near it).
  - **CAST** — `microShadow` in `src/voxel/surfelize.cpp`: the world's sun
    shadow is BAKED per surfel from the `VoxelField`, which by design holds no
    micro cells, so the bake consults each micro field directly (one binary
    verdict per surfel — the coarsest possible, and the same shape as every
    other baked shadow). The march is bounded by the object's world AABB and
    steps at a **quarter of the object's own voxel** (the world bake's 0.1 m
    DDA is wider than a 5 mm object and steps straight over it), and it needs
    its **own ray origin** (`pos + n * 0.01`, not the world march's
    `pos + n * 0.3` — 0.3 m is above a 0.3 m-tall object: measured 1 surfel
    darkened instead of 7). `loadMicroObjects()` therefore runs BEFORE
    `rebuildSurfels()`, and the live-edit re-bake passes the same occluders so
    an edit cannot erase the shadow.
  - The occluder list points into `App::m_microFields`, so that vector is
    **reserved** before anything points into it: a `push_back` that reallocates
    dangles every pointer, and a garbage `voxel` of 0 makes the march's step 0
    — measured as a `--shot` spinning at 810 % CPU for minutes.
- Live edits cannot touch micro geometry: the micro worlds are outside the 16³
  chunk stream (an edit to the WORLD ground beside a micro object re-bakes that
  ground and re-applies the cast shadow).
- **A micro layer can be MOVED and TURNED live** from the World panel's
  Position/Rotation inspector. A micro layer's `pos` is the world position of
  the object's **min corner** (not a world layer's lattice offset), and
  `rot`/`rotX`/`rotZ` spin the object about its **bottom-centre pivot** — the
  same pivot the world uses, so "yaw about the base" means the same thing in
  both. The rotation is applied to the layer's RECORDS on its own fine
  lattice by `rotateMicroRecords` (micro_field.cpp), **destination-driven** so
  the rotated shape keeps its solidity (a forward map drops cells wherever two
  source cells round to the same destination and punches holes in the surface),
  and **not bounded by the layer's grid** (a 45° turn needs a wider footprint
  than the grid the object was authored in; clipping would cut it in half). Two
  details that are easy to get wrong:
  - the destination cells can go **negative** (a 90° yaw of an object longer
    in z than in x reaches x = −35) and a record's coordinates are `uint16`, so
    the records are emitted **rebased** — writing a negative cell wraps it to
    65535 and turns the object into a 65 k cell mess;
  - the pivot must stay fixed in world space while the shape spins, and the
    rotation moves the shape's min corner, so the world offset is corrected by
    exactly that shift (`minShift` cells). With no rotation the shift is zero
    and the offset is `pos` — unchanged.
  Applying a micro layer's transform re-bakes **only that object**
  (milliseconds); the world's Apply still triggers the full world reload.
  Gated by `tests/test_micro.cpp` (the pivot's world position is unchanged
  within 1 mm) and by `tests/micro_check.py` (the footprint's aspect flips and
  the base row does not move).
- **A micro object is manipulable with the MOUSE, and the obstacle is the
  owner id, not the geometry.** Three gates ask the world's code whether a
  layer is real, and all three refused a micro object for the same reason —
  it has no world owner id (it is a separate SVO world): the plain click
  that activates an object (`m_layers.layerId(picked) != 0`), the Move axis
  handles (`layerId != 0`) and the Rotate trackball (which asked
  `m_layers.layerBox()` — the WORLD box, empty for a micro layer — and the id
  again). Each of them must also accept `isMicroLayer(file)`, and the
  trackball's box must come from `layerBounds()` (which is micro-aware).
  The rotation's pivot comes from `App::layerPivotWorld` — the world's
  `layerPivot` cannot know a layer that is not in the merged world; the
  micro pivot is the bottom-centre of the object's RECORDS (the field's grid
  starts `kMicroMarginCells` before the first cell, so the records' min
  corner is the grid's origin plus the margin).
- **The live ROTATION preview of a micro object lives in the MICRO pass.**
  The splat pass's rotate preview is keyed by the world owner id
  (`surfelBelongsToLayer` refuses id 0), so it shows nothing for a micro
  object. The micro pass's world table carries its own rotation matrix and
  pivot, and the shader applies it **in the field's frame**: the rotation is
  applied at the ONE place the field is sampled (`microMapWorld` maps the
  world point into the baked frame and reads the field there; a rotation
  preserves distances, so the value needs no correction and the trace's step
  stays conservative). Everything downstream — the union field, the gradient
  and so the normal, the AO, the self-shadow — then works in the world frame
  and needs no change; only the material lookup (the octree descent and the
  cell that owns the surface) has to happen in the baked frame too. The
  matrix is the app's own: the old pose to the new pose, about the same
  pivot. Headless check: `VF_TEST_ROTATE_LIVE="90,0,0"` with
  `VF_ROTATE_LAYER=micro/alpaca.vxw`.
- **A micro object can MOVE ITSELF, and its skeleton is DERIVED, not
  authored.** A micro layer with `"behaviour": "grazer"` in the manifest walks
  around on its own and stops to graze. Nothing in the code knows what an
  alpaca is: `src/voxel/micro_rig.cpp` finds the bones in the object's own
  voxels, so a **newly imported model animates the moment it is loaded** — no
  per-object code, no per-object asset. Three rules that cost a session each:
  - the **spine** is the longer of the two *horizontal* axes, NOT the longest
    axis: an animal is usually TALLER than it is long (the alpaca is 1.3 m
    tall and 1.1 m long), so the longest axis is the vertical one and the
    derivation finds **no legs at all** (measured: 3 bones, 0 legs);
  - the **belly** is a *percentile* of the spine band's cell heights, not the
    band's minimum: a quadruped's front legs stand INSIDE that band, so the
    minimum is the hooves, nothing is "below the core", and the legs become
    part of the body;
  - a **leg reaches the ground**. The alpaca's coarse coat hangs BELOW the
    belly, and the drop test alone read two fleece locks as limbs: the rig came
    back with 9 bones / 6 legs instead of 7 / 4, and the phantom pair swung
    about the belly on every step — with every number in the log plausible. A
    cluster counts as a leg only if its bottom is within
    `max(2 cells, 6% of height)` of the object's own bottom. That stays
    generic: a model whose limbs never touch its base has no legs to animate.
  A bone is a **segment** plus a role, and the gait is driven by the ROLES
  (the legs swing in diagonal pairs, the head nods, the tail sways), so a cat
  animates the way a horse does. The rig is **calculated once and saved** — a
  cache next to the layer (`micro/alpaca.rig`) carrying the layer's signature,
  so an edited layer invalidates it and a missing one just means the rig is
  derived in memory. The cache is derived, so it is gitignored.
  - A skeleton is a **CHAIN**: a bone is a rigid transform (`R·p + t`), and
    its transform is its **parent's composed with its own** (`R_w = R_p·R_l`,
    `t_w = R_p·t_l + t_p`). The legs, head and tail hang off the spine. The
    bones used to be independent — each turned about its own joint in the
    REST frame — so when the spine bowed, the head kept turning about a joint
    that had already moved with the body and **the neck tore away from the
    shoulders** (what the user saw). It must be a general rigid transform,
    not "a rotation about a pivot": the composition of two pivot-rotations is
    not one. The field is the REST POSE, so the animated surface is found by
    sampling the field through the bone's **inverse** transform (`Rᵀ·(p−t)`);
    the shader applies the forward where the material is looked up, so the
    union field, the gradient (and so the normal), the AO and the self-shadow
    keep working in the world frame untouched. A bone's transform starts as
    the **identity** — the upload once wrote the bone's *joint* into the
    translation slot and transported every object by metres (the vase and urn
    vanished).
  - **The rig's points are in the FIELD's frame but the shader looks them up
    in the object's ANCHORED frame** (the field's frame plus the placement).
    Out of step, the nearest bone is garbage, the field is sampled through a
    wrong rotation, and **the animal does not move at all** — with every
    number in the log correct. The rig is shifted into the anchored frame
    when it is handed to the GPU.
  - **The head is a CHAIN of three links, not one bone.** A single
    `Head` bone turns the whole neck about its base: one hard crease at the
    shoulder, a rigid pole above it, and a wedge opens on the outside of the
    bend — the neck "loses volume" and reads as a hinged prop. The front
    extension is emitted as `Neck`, `Neck`, `Head`, each a child of the
    previous, and `animateBones` gives each link `headTotal / linkCount`, so
    the neck CURVES while the tip still turns by the full angle (the links
    compose). A rig with one `Head` bone divides by one and behaves exactly as
    before. The count is fixed and the geometry comes from the object's own
    voxels, so a newly imported model gets the same chain. Raising the shader's
  - **Grazing keeps all four feet on the ground.** The spine no longer bows
    during a graze (the body stays level) and the gait swing is neutralised as
    the graze blends in, so rigid legs — which cannot extend — stay planted;
    the head reaches down through the neck alone (`headTotal` 0.50 → 0.70).
    A spine bow tipped the body and lifted the back feet off the ground.
    bone capacity 8 → 12 (`MicroWorldRow` 1392 B) is what makes room for it: an
    alpaca rig is 7 bones without the chain, and a silently truncated bone list
    makes every parent index above the cut name the wrong bone.
    `VF_TRACE_RIG=1` logs the roles, parents and posed tips at frame 0.
  - **A headless shot of a walking animal is NOT deterministic** — the
    behaviour advances with the frame clock, so two runs of the same binary
    differ by tens of thousands of pixels and a shader A/B is noise.
    `VF_TEST_BEHAVIOUR_FREEZE="name:dx,dy,dz:headingDeg:gait[:graze][;…]"`
    pins the transform, gait phase and graze blend (`MicroBehaviour::pinPose`)
    while keeping the ground clamp, and every A/B render then also passes a
    fixed `--animtime`.
- **The fur must not SLIDE.** The texture is bound to the SURFACE, not to
  the world, so the micro shader samples the atlas at the point's REST-POSE
  position — the very point the field is sampled at. A world-space sample
  slides over the animal as it walks and as its bones swing.
  **The NORMAL has to travel with the skin too**: `detailAlbedo`/`detailNormal`
  pick their triplanar axes from the normal they are handed, so passing the
  ANIMATED normal makes the fur pattern crawl over the body on every bone
  rotation (the graze bows the spine 35°). The shader un-bones the normal into
  the rest frame, samples there, and re-bones the bumped normal for shading
  (`microDirUnbone`/`microDirRebone`/`microDirFromBaked`). **Which bone owns a
  point is decided in the REST frame, and getting that wrong is what made the
  fur slide.** `microBoneAt` must un-bone the POSED point with EACH candidate
  bone's own transform and measure the result against THAT bone's own rest
  segment, then take the nearest; asking which REST segment is nearest the
  POSED point (the old rule) reclassifies whatever the pose moved. The
  diagnostic (`VF_TEST_FUR_STAT=1`) poses each exposed rest cell by its
  rest-pose owner before evaluating either rule, so it measures a configuration
  the renderer actually visits. Measured on the alpaca at a full graze: the new
  rule misclassifies 1.4 % of surface cells (0.3/51.4 mm mean/max shift;
  neck/head 0.2 %) while the old rule misclassifies 65.7 % (16.6/186.8 mm) —
  the fleece sampled a point up to 0.19 m away and the neck deformed as if it
  belonged to the head. At rest every candidate returns the same point, so the
  rule reduces to plain nearest-segment.
  `VF_TEST_FUR_STAT=1` prints per-object shader-vs-rest, old-rule, and
  walk-pose-A->B drift at frame 0; read it, not the picture.
  The walk leaves a small residual seam drift at the hip/belly: between gait
  phases 4-5 % of surface cells change bone with ~3 mm mean texture drift
  (max 160 mm, dominated by leg<->leg and leg<->spine flips near the hips and
  tail sway). Rendered walk sweeps (gait 0/pi/2/pi/3pi/2, close camera) show
  continuous fleece with no visible sliding or seams — the residual is confined
  to fleece-covered hip cells and is below visibility.
  **The staged Move preview is a FIELD TRANSFORM, not a display offset.**
  `microMapWorld` applies it through `microShadeToBaked` (move, then rotation,
  then the behaviour), so trace, depth test and every surface lookup share one
  frame; `main()` no longer shifts the hit point and `microMapShade` is just
  `microMap`. It used to be a display-only shift applied AFTER the trace,
  which meant the covered pixels were the old silhouette, the depth was the
  old depth, and shading sampled the object beside the one on screen.
  Verified headlessly: `VF_TEST_MOVE_LIVE="0.5,0,0,micro/alpaca.vxw"` and a
  frozen pose offset by the same 0.5 m are pixel-identical (mean |d| 0.01,
  0 px > 10).
  **The fleece is GEOMETRY, not just the fur photo.** `tools/micro_voxel.cpp`
  displaces the fleece surface by a per-region staple length (back/neck 5 cm,
  head 4, legs 2.6–2.8, ears 0.8; the muzzle, eyes and hooves get none). A
  smooth 5 cm wave at an 8 mm lattice is INVISIBLE — measured, the alpaca read
  as "no fur visible except for the texture" — so the noise is stretched along
  Y (the strands hang) and its finest octave sits AT the lattice pitch, which
  breaks the silhouette into tufts. Regenerate with
  `vf_microvox --alpaca --voxel 0.008 --out alpaca`; it writes into
  the ACTIVE SCENERY's `micro/` (see Sceneries), NOT the working directory.
- **The AI can tell an animal what to do.** `set_behaviour` is a chat tool:
  "let the alpaca run" becomes `{"name":"alpaca","command":"run"}` and
  `App::setMicroBehaviour` puts the animal into that command. The commands
  (run, walk, graze, stop, auto) are the same set the behaviour's own state
  machine uses, so an instruction and the animal's choice are one mechanism.
  The behaviour is a pure transform, so the instruction is just a field on it;
  the collision response stays in the app.
  - **A manifest field the app's writer does not emit is a silent trap**:
    `writeManifest` dropped `behaviour` until it was fixed, so one app run
    rewrote world.json without it and the alpaca stopped walking. A field
    added to `WorldLayer` must be added to the writer too.
- Coverage: `tests/test_micro.cpp` (20 cases) pins the SDF's sign convention and
  half-cell offset, the eighth-voxel quantisation, the margin, the dense field
  against the CPU field, the brick packing, a CPU replica of the shader's
  trace finding the object's **surface** (not the box's), the field's
  continuity across a brick boundary — with a negative control proving that
  check can detect the brick-clamped field — the conservative filler outside
  the grid, the rotation pivot, pickability, the cast shadow, the fur-card
  contract, and the mesh path's packed vertex lane + per-vertex appearance
  (0 missed on the shipped alpaca). See
  `.opencode/wiki/concepts/micro-voxel-svo-overlay.md` and
  `.opencode/wiki/concepts/geometry-format-policy.md`.
- **The animation studio POSES a rig and stores the pose as a keyframe.**
  `--anim --anim-layer micro/alpaca.vxw` (or `./animation_editor.sh`) targets
  ONE micro layer by name; locomotion is frozen so the animal stays put. In
  the **Animate** section (`Ctrl+7`), select a bone in the Skeleton list and
  three rings appear at its joint in the viewport. **Each ring is the
  PROJECTED CIRCLE of that bone's own axis** (local X / Y / Z), so a ring
  always lies in the plane it rotates about. The object trackball's fixed
  screen shapes (circle / wide ellipse / tall ellipse) are NOT usable here: a
  bone is arbitrarily oriented, so a fixed screen ellipse claims a plane the
  bone does not have and which ring "was" X would depend on the camera — that
  was the first version, and it read as wrong orientations. Dragging a ring
  intersects the pointer with the ring's PLANE and tracks its ANGLE around the
  joint; the delta is composed as `R * axisRotation(localAxis, dAngle)` and
  decomposed back into `rotDeg` (`boneEulerMatrix`/`boneEulerFromMatrix`, the
  exact inverse pair `sample` also uses — validated by a round-trip test).
  The value is **written as a `BoneKey` at the playhead**, so the pose on
  screen IS the pose stored — there is no preview transform to drift.
  Four rules make it behave: the grabbed ring's plane is FROZEN at the drag's
  start, so the drag cannot jump as the bone turns under the pointer; a new
  key is SEEDED from the pose already authored at that time, so touching a
  ring never snaps the bone to rest; keys are quantised to `1/fps`, so one
  drag updates ONE key instead of hundreds; and the first drag with no clip
  creates and selects one (`studio`), because a key needs somewhere to live.
  Bones are a CHAIN, so the UI only ever authors per-bone LOCAL `rotDeg` —
  never a world matrix. **A bone is edited by its JOINT and its LENGTH, and
  moving the joint resizes implicitly.** The `length` drag moves the TIP along
  the bone's own direction (joint fixed). The **joint** moves via the gizmo's
  CENTRE DOT (drag it, and the bone slides in the camera plane) or the
  `joint X/Y/Z` fields — and the TIP stays put, so the length and direction
  change IMPLICITLY; that is the resize, and it is why there is no separate
  "translate the whole segment" mode. A parent whose tip WAS that joint
  stretches with it, so a connected chain stays connected instead of tearing
  (`studioMoveBone`). Both paths re-upload the segments — they are uploaded
  ONCE at load and otherwise static, so an edit MUST go through
  `studioUploadRig()` → `MicroSvoPass::setBoneSegments` +
  `FurPass::setBoneSegments` (the fur keeps its own copy in the layer's frame,
  `FurObject::rigFrame`); without that the drawn skeleton and the CPU rig move
  while the BODY keeps the old capsule. Measured: `VF_TEST_BONE_LENGTH="1:0.12"`
  turns a 0.5016 m leg into 0.1200 m with the posed length matching exactly,
  and with the bone posed 40° the frame changes by 3,004 px in a coherent leg
  region — at REST the skinning is the identity, so a length edit is invisible
  until the bone rotates (a 0.55 → 0.30 m spine at rest moves only 674 px).
  `VF_TEST_BONE_MOVE="7:0,-0.10,0"` on the head gives length 0.1114 → 0.1973,
  tip moved 0.00000, and parent 6's tip moved 0.10000. The same upload makes
  the influence-radius slider real; it used to change the CPU rig only.
  The panel's pose readout is
  **interpolated**: the playhead is almost never exactly ON a key, so it shows
  the blend the rig is actually using and edits it with the same auto-key rule,
  plus an **Ease out** control (Step/Linear/Smooth) for the segment starting at
  that key. The blend lives in ONE function — `sampleTrackEuler` — which
  `MicroClip::sample` poses the rig with AND the panel displays, so the editor
  cannot hold a second opinion about the curve.
  `VF_TEST_BONE_DRAG="<bone>:<x|y|z>:<degrees>"` drives the SAME
  `studioBeginBoneDrag`/`studioApplyBoneDrag` path with no mouse, from two
  points ON the ring, and logs the stored key plus the posed tip — a UI
  feature only a mouse can reach cannot be gated. Measured on the shipped
  alpaca (spine along +Z, joint `(-6.316,0.406,18.728)`, ring 69 px at 2 m):
  X 30° → key `(30,0,0)`, tip `(-6.316,0.130,19.206)`; Y 30° → key `(0,30,0)`,
  tip `(-6.040,0.406,19.206)`; Z 30° → key `(0,0,30)` and the tip does NOT
  move (the spine points along its own Z). All three are the exact
  right-handed rotation about the bone's axis. Note `std::max(1,
  m_args.width)` fallback in `viewportLogical()`: ImGui's DisplaySize reads
  back NEGATIVE before the first frame, and a headless `--shot` may never
  build one, which put every gizmo off-screen until it was fixed.

## Mesh actors — a raster mesh, shaded by the field
- **Split:** a micro object may be moved and turned as a WHOLE (one continuous
  transform at field-sampling time); the moment two parts move RELATIVE to each
  other it is a triangle mesh. The alpaca is
  `assets/models/alpaca_mesh.stl` (Z-up, `"meshUp": "z"`; the conversion is a
  proper rotation `(x,y,z) → (x,z,−y)`, never `mesh_import`'s mirroring
  `swapYz`). `alpaca.skin` and `alpaca.rig` next to it are DERIVED side-cars
  (gitignored cache or regenerable), not sources of truth.
- `shaders/micro_mesh.{vert,frag}` write the same G-buffer the traced path
  writes (hdr/gpos/gnorm, hit type 2), so nothing downstream can tell which
  path drew the object. The vert does smooth linear-blend skinning with weights
  recomputed from the kernel (`microBoneWeights`); the frag samples the REST
  field for the detail albedo/normal, AO and self-shadow, and takes the
  **material from the packed per-vertex lane** (`meshVertexWord`, byte 1; 255 =
  fall back to the field lookup). The lane is `flat` - a material ID cannot be
  interpolated across a seam. There is no vertex buffer: one storage buffer of
  `(rest.xyz, packed lane)` records, selected per object by `firstVertex` + push
  constant.
- The world/micro depth verdict is a DISTANCE comparison against gpos, and it
  must read the **pre-mesh snapshot** (binding 41) - reading the live image the
  pass itself writes let a sibling fragment's store decide the verdict and
  flickered the silhouette run to run.
- The material is per VERTEX because an STL carries none and the mesh's surface
  and the field's differ by up to a cell: a per-fragment lookup MISSES near
  every edge, and a miss has no correct fallback. The loader's 2-cell
  `nearestRestSolid` resolves all 54,138 vertices of the shipped asset, and the
  records carry no per-cell tint (colour/palette 1.009 at p1/p50/p99), so a
  material ID reproduces the look.
- Policy, phase table and the measured gates:
  `.opencode/wiki/concepts/geometry-format-policy.md`.

## Fur cards — a translucent layer over the micro objects
- **A micro object is a SPHERE-TRACED SOLID: exact, opaque, hard-edged.** That
  is right for a vase and wrong for an animal, whose coat is fuzz and whose
  SILHOUETTE is the thing that says so. The fur is a separate, TRANSLUCENT
  layer of **hair cards** — flat ribbons standing OUT of the surface, each
  with a soft alpha profile across its width and a taper along its length.
  One card stands for a clump of strands, so the cost scales with clumps.
- **Why NOT the world's splats.** A surfel is a disk lying IN the tangent
  plane, and the opaque base seal (the nearest fragment written at alpha 1)
  is exactly what turns a lone silhouette splat into a hard-edged blob — the
  documented fix is a coverage count in the unused D24_S8 stencil, not kernel
  tuning. The fur sidesteps the whole question: it composites over an
  already-opaque body, so transparency is correct by construction and the sky
  only shows where a card reaches past the silhouette.
- **The cards are generated on the CPU** (`src/voxel/fur_cards.{hpp,cpp}`) from
  the field's SURFACE cells (a solid cell with a non-solid neighbour) whose
  material grows fur — **21 `fleece`**; the vase and the urn (20 plaster) grow
  nothing. Six cards per surface cell, 26 mm long, 4.5 mm wide, tilted 12–38°
  out of the surface, groomed down it, each with a CURL. The alpaca:
  **122 772 cards, 15.7 MB**, **~200 ms** at load. The cards live in the field's LOCAL frame, so the
  layer's placement and the live rotation preview are applied by the shader
  exactly as the micro overlay applies them to the field.
- **The pass is a RASTER pass** (`shaders/fur.vert`, `fur.frag`,
  `fur_composite.comp`, `src/render/fur_pass.*`) that runs right after the
  micro overlay and composites into the SAME HDR image: one instanced quad per
  card, four vertices, no vertex buffer, ONE draw call for every object. The
  cards accumulate six alpha-weighted terms into four additive rgba16f
  targets (`sum a`, `sum a*ndl*shadow`, `sum a*ao`, `sum a*mat` | `sum a*p` |
  `sum a*n` | `sum a*alb`), and a small composite dispatch over the same
  screen rect evaluates the per-pixel lighting model and the
  `1-exp(-sumA)` coverage. The G-buffer's world position is the depth
  reference (a card behind the body or behind the world is discarded in the
  fragment shader), so it needs no depth attachment and touches no opaque
  pass. It is INERT when no object carries fur: the draw and the composite are
  skipped and the frame is byte-identical. `VF_FUR=0` is the escape hatch.
  **Measured 2026-10-25: the coat went from 183-211 ms to ~0.1 ms of GPU
  time** on the camera that used to be the worst case (640x360, alpaca
  3.6 m away) - see `.opencode/wiki/concepts/fur-raster-parity.md`. The
  previous version was a compute ray marcher: every pixel walked the bucket
  grid and blind-tested every card in every cell it crossed (~300 card tests
  per pixel, each a 96 B record fetch plus two `mat3` multiplies), so the
  cost scaled with the card POPULATION instead of the pixels a card covers.
  Two rules carried over and must not be dropped: the quad is WIDENED by the
  curl amplitude (the strand's centre line wanders inside the ribbon's plane,
  so the geometry has to contain the wave), and the fragment reads the card's
  REST position/normal for the texture and the detail normal before re-boning
  - sampling in the animated frame makes the fleece crawl over the body.
- **Four things decide whether the coat reads at all**, and all four are
  measured, not argued:
  1. **The ribbon must be BILLBOARDED about the strand** (its width axis
     perpendicular to the strand AND to the camera). A width axis taken from
     the surface puts the ribbon in the tangent plane, so at the silhouette —
     where the fuzz is most wanted — it is edge-on and vanishes. The
     billboard left the changed-pixel count at 16 % of the near frame but
     took its MEAN |diff| from 32 to 53, and the high-frequency noise from
     18.4 to 15.4 (the bare body is 12.8).
  2. **A card must never be thinner than ~1.5 px.** A sub-pixel card either
     misses the pixel grid or lands on it whole, and the coat turns to
     speckle; the card is widened to 1.5 px and its alpha scaled by the same
     factor, so the ink is conserved. This alone took the high-frequency
     noise from 20.9 to 19.0.
  3. **The cards must be DENSE.** Two per cell left gaps (the coat was
     sparse at close range).
  4. **The strands must be CURLY, and the amplitude is measured against the
     clump's WIDTH, not its length.** The centre line wanders across the
     ribbon's plane in a wave that is zero at the root (where the strand is
     anchored) and grows toward the tip; the ribbon's PLANE is unchanged, so
     it costs one sine and the ray/plane intersection stays exact.
     **The first attempt got the attribution wrong, and the NEGATIVE
     CONTROL caught it.** A sweep that varied the curl, the width, the
     density and the length together said the curl had taken the coat's
     high-frequency metric from 16.1 to 12.7 — but re-rendering with ONLY
     the curl removed changed it by 0.03. The win belonged to the DENSITY
     and the WIDTH. And the direction was backwards: a big curl (0.45) makes
     the coat **BLURRIER**, not softer, because a wave that wanders many
     clump-widths sideways smears the strand's ink over a band (the metric
     fell to 12.70, BELOW the bare body's 13.48 — the coat read as a haze).
     The measured default is an amplitude of **0.20** (about two clump
     widths): the coat's detail is 14.76 against the body's 13.48 — the
     strands are READABLE — and its luma spread 36.98 against the body's
     28.82, so the fleece's texture still shows.
- **The strand's direction was a BUG, and it is what the "spikes" were.**
  The obvious spelling — `groom*cos(spin) + t2*sin(spin)` — is not a
  rotation unless the groom happens to lie along t1, and the groom is the
  projection of "down", so it generally does not. The length then varied
  with the spin, and at the spin where the two terms cancel the direction
  was pure numerical noise: the card degenerated into a **spoke pointing
  straight out of the surface** (measured: the strand's angle to the normal
  ranged 8.6°–89.8° instead of the intended 12°–38°). Expressing the groom
  in the surface's tangent frame and rotating THAT keeps the length at one.
- **The coat FOLLOWS the object it belongs to**, and there are three
  transforms in that chain, in the micro overlay's order: the **behaviour**
  (the animal's walk — the OUTERMOST transform, undone first into the
  field's frame), the user's **rotation preview**, and the **Move preview**
  (the innermost, a rendered-position offset). The fur's table carries the
  behaviour's offset/rotation/pivot and the app mirrors them from the micro
  pass every frame, exactly as it mirrors the rotation preview.
  **The walk is not optional**: the alpaca is a grazer, so a coat left in
  the rest pose would hang in the air where the animal used to be.
  **The PER-BONE animation is landed** (it was missing when this note was
  first written): each card carries its rest-pose bone index
  (`FurCard.shade.w`), `FurPass::setBoneRotations` uploads the animated bone
  transforms, and `fur.vert` evaluates `furBoneWeights` at the card's ROOT once
  for all four quad vertices (so the ribbon cannot shear), un-bones the ray
  with `furBlendUnbone`, and re-bones the shading point/normal with
  `furBlendRebone` under the same weights. A card with no rig falls back to the
  side-car's stored bone index. So the coat follows swinging legs instead of
  hanging in the rest frame.
- **The coat is configurable in the GUI**: the Rendering section carries its
  SHAPE (density, strand length, clump width, curl amplitude and cycles, and
  how far a strand stands off the surface) and the Textures section carries
  the **material** that wears it (a coat is a property of the material, not
  of the object). The sliders REBUILD the coat — the cards are a CPU
  product, a few hundred milliseconds — and they apply on RELEASE, not per
  tick. A rebuild keeps the live preview: the Move offset and the rotation
  pose live on the fur objects, so a coat rebuilt mid-drag does not drop
  the drag.
- **The alpha is a Gaussian across the width** — the same kernel shape the
  splat backend uses, but on a sliver instead of a disk, so the edges are
  transparent rather than a hard rim. The accumulation is the standard
  many-layer approximation `1 - exp(-Σα)`, which is exact for the small
  alphas a coat is made of, and the coverage composites the fur OVER the
  body. The card record is 96 B, six vec4s (the sixth is the curl).
- **The meadow got the same treatment**: a grass blade whose centre line is
  straight and whose width tapers to a point reads as a spike, so the blade
  now arches (quadratic, the bend growing toward the tip), keeps much more
  of its width, and fades over the last fifth instead of the last tenth.
- **The texture is sampled PER CARD**, not once per pixel: the fleece's
  clumps are centimetres across, and one flat colour for the whole pixel
  reads as washed-out plastic. The sky ambient is evaluated ONCE per pixel
  (the sun term is the cards' average) — evaluating the sky per card costs a
  sky evaluation per card hit, and a pixel through the coat hits a dozen.
- Gate: `tests/fur_check.py` (the `fur` group) **pins the animal's pose**
  (`VF_TEST_BEHAVIOUR_FREEZE`) in every render, so the noise floor it measures
  first is a DETERMINISM test and must be **0 px** — two renders of one pinned
  pose are byte-reproducible. Clearing `behaviour` in the manifest is NOT
  enough and must not be reintroduced: the layer also carries
  `"command": "auto"`, which keeps the animal walking on its own, and mutating
  a TRACKED file from a gate races the app's own rewrite of `world.json`
  (measured floor without the pin: 12,000–14,500 px, all walk phase). Then the
  signal (the alpaca's pixels must change), the
  **confinement** (the change must be a compact blob, and the house view must
  be untouched), the **shape** (measured INSIDE the coat's footprint, not a
  fixed rect — 76 % of that rect is scenery: the coat's detail must exceed the
  bare body's, and its luma spread must stay ≥70 % of the body's; a
  translucent layer AVERAGES the crevices it covers, so it compresses
  large-scale contrast even while it adds texture — 22.90 vs 28.35 measured),
  the **backend-independence** (the
  SVO reference must show it too) and the **escape hatch** (`VF_FUR=0` must
  load no fur object and render the same frame). `tests/test_micro.cpp`
  gains five cases: only a fur material grows a coat, the roots sit ON the
  surface while the strands point OUT of it (and their angle to the normal
  stays inside the requested range — the check the degenerate direction
  failed), two builds of the same field yield the same cards, and every
  card is filed in a cell that holds it.

## Shaders — data-only rule
- `shaders/svo_raymarch.comp` is the SVO reference shader (+`taa_resolve.comp`,
  `post.comp`); `shaders/splat.{vert,frag}` are the primary
  splat path. Shared lighting lives in `common_base.glsl` (sky/PBR/AO/flora/fog,
  `applyFlora` with per-backend shadow dispatch) + `common_svo.glsl` (SVO
  traversal + `shadeTerrain`) + `common_splat.glsl` (splat marches +
  `shadeSurfel`/`shadeWaterSplat`).
- **A pass that writes the G-buffer with `imageStore` is exposed to the
  late-depth-test hazard, and the project's raster mesh pass HAD it — SETTLED and
  FIXED 2026-11-13.** A pass that writes the G-buffer with `imageStore` from the
  fragment stage is not ordered by the depth test: `layout(early_fragment_tests)`
  is inert on this NVIDIA driver (declared, pair unchanged, and Vulkan exposes no
  `earlyFragmentTests` device feature to query), and a LATE test does not suppress
  a store. So two fragments covering one pixel are two racing writers.
  The measured chain: the same alpaca traced from its field (`VF_MESH=0`) gives a
  **0 px** duplicate pair while the raster path gave thousands, so the raster pass
  owned it; unspecified barriers / gpos snapshot / queue drain / cull toggles did
  nothing; and the decisive fork was that the two OPPOSITE cull conventions left
  near-DISJOINT residuals (4,536 px unculled, 2,475 px with the shipping front
  face, 693 px with the opposite one; Jaccard of the two residual masks **0.002**,
  5 px of 3,163 overlapping) — every ambiguous pixel was decided by WHICH WALL
  SURVIVED, which is double coverage of a closed shell, not a barrier race.
  Two changes, both in the shipping path:
  1. **Consistent outward winding at load** — `orientMeshWinding()` in
     `src/voxel/micro_mesh.cpp` (weld by quantised position → BFS flip → signed
     volume outward check). Generic, so any imported model is repaired. The
     shipped `alpaca_mesh.stl` needed it: 7,008 of 26,897 shared edges (26.1 %)
     were traversed the SAME way by both neighbours, i.e. a quarter of the body
     faced inward. It also fixed `assignMicroMeshAppearance`, which took the face
     normal as the AO sampling direction and had been sampling the interior.
     Backface culling is therefore ON (`VF_MESH_CULL=0` cull none, `=2` opposite
     front face: diagnostics only). Culling alone took the pair 4,536 → 291 px.
  2. **Depth prepass + `EQUAL`** — closes the rest. `m_meshDepthPipeline` is a
     VERTEX-ONLY pipeline (no fragment stage, so it cannot store a texel) that
     writes the nearest depth; a `VkMemoryBarrier2` (EARLY|LATE_FRAGMENT_TESTS,
     DEPTH_STENCIL_ATTACHMENT_WRITE → READ|WRITE — dynamic rendering has no
     implicit subpass dependency) separates it from `m_meshPipeline`, which now
     has `depthWriteEnable=FALSE` and `depthCompareOp=EQUAL`. Exactly one fragment
     per pixel can then write the G-buffer. Measured: **291 → 0 px, byte-identical**
     at the flicker camera, and the cull-NONE control is 0 px TOO (the mechanism
     proof: with no fragment shader, contending fragments resolve by the
     rasterizer's min-depth rule instead of arrival order); shipping vs cull-NONE
     is 0 px, and cull BACK can only draw outer walls, so no inner wall is shown
     any more. The 614 px that moved against the pre-prepass build are that
     (median +6.4 luma, all interior, zero body→background). The G-buffer-as-colour-
     attachments redesign is therefore UNNECESSARY and stays unbuilt.
  Gate rule: measure `0 px` at the flicker camera
  `--cam -4.9 1.25 20.6 -6.32 0.75 19.2` (15 px at a low-overlap viewpoint is a
  false green), behaviour frozen, and remember `VF_TEST_BEHAVIOUR_FREEZE` parses
  `name:offset:heading:gait:graze:clipTime` — a value in the wrong slot parses
  fine and means something else. A headless `--shot` never advances the clock
  (`m_animTime` = `args.animTime`, default 0), so two pinned-pose renders must be
  BYTE-identical and a tolerance is a false green.
  See `.opencode/wiki/concepts/geometry-format-policy.md`.
- Surfel layout (80 B, 5×vec4, std430): `pos_rU` (w = radiusU, along the
  stored tangent), `normal_rV` (w = radiusV, across), `bent_sh` (bent normal +
  baked shadow), `mat_ao` (mat/refl/rough/packed metadata), `tan_aspect`
  (xyz = in-plane unit tangent; w = per-cell texture override; zero tangent =
  isotropic disk). `mat_ao.w` is
  `AO + 2` for water and `AO + 8 + 16*ownerId` for a placed object owner
  (IDs 1–254); ID 0 object/live geometry stays unowned. Packing happens after
  AO smoothing, which otherwise averages the metadata away. A fraction in
  `mat_ao.x` is a shape flag (+0.375 = voxel face square, see thin solid
  structures above; +0.25 = single-face disk, unused by the shaders); every
  material reader must round.
  `shaders/common_surfel.glsl` is the shared decoder/encoder contract for the
  forward, GPU-cull, and tile shaders. The selected-owner `RotUBO` carries
  the relative rotation and an optional Move translation; shaders compare the
  decoded owner ID with its row-2 owner lane, so only the selected file's disks
  move. Terrain, water, and every other owner remain fixed. Rasterized
  as instanced quads drawn back-to-front per chunk; fragment does ray/disk
  intersect + one pure 2D Gaussian kernel (`alpha = opacity·exp(-0.5·d2/σ²)`,
  centres fill via source-over accumulation — no opaque core, no rim step).
  A depth-only prepass writes the nearest full-disk plane depth with the
  fixed-function gl_Position depth (no `gl_FragDepth` writes anywhere, so
  all passes keep early-Z and only front fragments shade — this is what
  keeps close-up overdraw bounded). An opaque **base** draw (depth-compare
  EQUAL, no blend) then writes the nearest fragment's colour with alpha 1
  at every covered pixel, so the sky can never bleed through low-alpha disk
  rims; a blended **band** draw applies `-VF_SPLAT_DEPTH_TOL` as a dynamic
  rasterizer depth bias (`vkCmdSetDepthBias`) and LESS-tests against the
  prepass, blending only the front surface's Gaussian coverage over the
  base (same-chunk far surfaces can't source-over in draw order). Water
  tests the prepass depth directly. VS projects with honest `w = vz` (never
  clamp: it smears behind-camera corners into giant blobs); backfaces
  collapse except when a per-frame CPU probe finds the camera buried in
  solid (`setBuried` → two-sided shells).
- Shadows for splats are BAKED per-surfel on the CPU (`shadowMarch` over
  `VoxelField::sample`, binary like SVO `softShadow`); the GPU shadow march
  (`softShadowSplat`) only serves the water path. `objDist` returns METERS
  (`r8_snorm × 1.26`); empty reads exactly `+kObjVolMax` (no info beyond).
  The sidebar toggle is **Shadows** (render-flag **bit 1**, renamed from
  "Sun shadows") and it gates EVERY occlusion march now: the baked sun `sh`
  AND the point-light visibility marches inside `applyLights()` on both
  backends. It also interacts with bit 8: `aoShEnclosure` requires
  `(gRenderFlags & (256|3)) == (256|3)`, so clearing bit 1 (`=253`)
  disables the enclosure proxy too — an A/B that clears only bit 1 changes
  cave shading on both backends by design, and `VF_RENDER_FLAGS=255` (bit 8
  clear) is the pre-lights escape hatch, not a bit-1 one.
- **Enclosed-space shading + light sources** (render-flag **bit 8**, default
  ON — `m_renderFlags` is now 511; `VF_RENDER_FLAGS=255` is the bit-exact
  pre-lights escape hatch). `skyVisibilitySvo` / `skyVisibilitySPlat` cast one
  ray along `mix(bent, +Y, 0.65)` and return 0/1, so a cave or a room reads as
  enclosed instead of open sky. Enclosed surfaces scale the analytic sky
  ambient by `mix(1, 0.16)` and the IBL by `mix(1, 0.04)`, then get an
  albedo-scaled fill (`vec3(0.075,0.08,0.09)·enclosed·(0.35+0.65·ao)`) —
  WITHOUT that fill the removed daylight just pushes them under
  `visual_check`'s 5 % black-in-silhouette gate (measured house 7.21 % → 4.26 %
  with it). **The splat sky test uses `objDist` ONLY**: `heightAt` reports
  "solid" for every point below the terrain surface, which marks any interior
  dug into a hillside (and any floor under a smoothed height texture) as
  underground. A heightfield cannot have overhangs, so terrain can never
  occlude an upward ray; the per-light shadow test still marches terrain,
  because a lamp behind a hill must not light the far side.
- **Light sources**: only the **sun/moon** and **visible emissive materials**
  may light the scene. Legacy `world.json` `"lights"` point sources are ignored
  (with a warning); `vf_mcp add_light`/`update_light` are disabled, while
  `list_lights`/`remove_light` remain for cleanup. `App::uploadLightSources()`
  builds the emission table from palette `kEmissive` mats 9-15 plus atlas
  textures flagged `"emissive"`, then enumerates **exposed cells above
  `WATER_LEVEL`**. Submerged emitters may self-glow but never cast invisible
  point light onto the surface. Clusters are bucketed on a 1 m grid, sorted
  count-desc/key-asc, thinned to 1.5 m, and lifted at most 0.85 m into air; if
  no air is found the cluster is **dropped**, never placed by a last-resort
  offset inside/through solid geometry. The resulting set fills the 256-slot
  std140 UBO at **binding 25** (budget 192, per-pixel K=4), declared in
  `common_base.glsl` and read by `applyLights()`. Upload only after every pass
  `init()`; re-derived on atlas/world reload. `VF_TEXTURES=0` still kills both
  texture emission and its derived light. `tests/reflection_check.py` proves a
  bright authored lamp changes zero pixels, and `test_store` pins submerged
  emitter rejection.
- **Photo textures** (both backends): a `world.json` top-level `"textures"`
  array (`{file, mat, scale}` in m/tile, optional `emissive` +
  `emissiveScale` — written ONLY when set, so manifests that never used them
  round-trip byte-identically; paths relative to the manifest)
  binds a PNG/JPG per material into a fixed 17-layer **512²** atlas (layer ==
  mat; `TexAtlas`, bindings 22/23 shared by splat + SVO). `TexAtlas::kTexSize`
  is the only hardcode (mips/staging/blits derive from it); the shipped
  sources are 512², so raising it 256→512 recovered art that was being
  box-filtered away (VRAM 5.9→23.8 MB). Measured effect is real but modest
  (+4.8 % near-field HF energy) — resolution is a sharpness fix, not a
  realism lever; see `.opencode/wiki/concepts/texture-resolution.md`.
  `detailAlbedo`
  replaces the palette albedo with a **triplanar** world-space sample
  (world-locked, no UV unwrap; cannot do unique per-face art) and keeps the
  universal mottling/grain. `detailNormal` (render-flag **bit 7**, key **B**,
  default ON) adds a Sobel-of-luminance bump over the same projection —
  shading normal only, so `oGNorm`/SSAO/SSR are untouched, foliage skipped,
  no-op when untextured (`VF_TEXTURES=0` stays bit-exact); `kDetailRelief`
  0.08 ≈ +40 % HF energy. Missing files/entries fall back to the palette
  and never abort the world; `VF_TEXTURES=0` zeroes the slot table (bit-exact
  escape hatch). A per-cell override rides word1 byte 0 (see "Brick packing"
  below) and `tan_aspect.w`: `sampleTex` takes
  `slot = gTexOv > 0.5 ? round(gTexOv) : matTex[mId]`. The atlas reloads with
  the same layer-poll as world reloads (`reloadTexAtlas`).
  **Swapping is a GUI action**: the sidebar's **Textures** section lists
  every file in `assets/textures/` per material; a change rewrites only the
  `textures` key (`worldfile::writeTextureManifest`, layers + unknown keys
  preserved verbatim) and re-uploads. The shipped photos come from
  `tools/fetch_textures.py` (ambientCG CC0, mean-matched to the palette so a
  swap keeps the material's colour identity); `gen_textures.py` is the
  offline set. See `.opencode/wiki/concepts/texture-atlas.md`
  + `per-cell-texture.md`.
- Terrain: bilinear `heightAt()` over `uHeight` (**rg32f**: R=top world Y,
  G=material/255); terrain material from `.g` (`heightMatNearest`).
- Objects: brick SDF + material byte; **bit 7 of word1.mat = object flag**
  (set by the bake when the object field wins a cell) drives
  `isObjectSurface()` → SVO-gradient normals and brick materials.
- SVO shadows are exact binary DDA hits (`softShadow`); splat shadows are the
  same verdict baked per-surfel on the CPU, so both backends agree. The coarse
  r8_snorm 256³ object volume (clamped ±1.26 m) is only marched on the GPU for
  the splat water path now.
- Water plane `y=-0.9` bidirectional (`waterHit` above+below), `gUnderwater`
  absorption tint, bed-absorption skip when submerged, fog `0.0012`, AgX
  (post pass; the in-shader `aces()` is dead code).
- Brick packing: `word0=r|g<<8|b<<16|sdfByte<<24` (decode `raw*VOXEL`),
  `word1=tex|refl<<8|rough<<16|(mat|objFlag)<<24`. Byte 0 of word1 is the
  **per-cell texture override** (phase 2; was an always-255 `a` filler that
  nothing reads — albedo comes from word0, and the water flag is `mat_ao.w`).
  `ChunkStore` mirrors it as `StoreCell::tags`; 0 = use the material's atlas
  slot. The live-edit overlay schema is 3 because that byte used to be
  uninitialized garbage, so a stale v2 file paints random atlas layers.
  Empty-cell fallback in
  `map()` is `max(-sdBox(p,cmin,cmax), VOXEL*0.5)` + 6-step bisection.
- Push block `RaymarchPush` (128 B, `svo_pass.hpp`): camPos/Right/Up/Fwd,
  `a=(tanHalfFov,aspect,extentX,extentY)`, `b=(worldSize,voxelSize,gridN,_),
  sunDir` toward sun, **`misc.y=animTime_s`** (the struct comment claims
  `misc.x` — the shader and `App::recordInteractiveFrame` actually use
  `misc.y`). Don't reuse
  `a.w`. See `docs/rendering.md`.

## Gotchas
- `WORLD/VOXEL/GRID_N/BRICK_N` are load-bearing; changing one requires
  updating heightmap encode, `worldfile` meta check, and shader constants.
- `heightmap_gen`'s PNG writer is hand-rolled stored-deflate;
  `rowBytes = 1+w*2`.
- `vf_tests` no longer depends on `vf_heightmap`; without baked assets
  `unit_tests` aborts with "run 'ninja -C build world' first" instead of
  triggering a bake.
- No validation layers installed; rely on selftest/visual_check + `VF_TRACE`.
- ImGui tables must respect `BeginTable()`'s bool result. A clipped
  `BrushModes` table at 960×540 returned false, then an unguarded
  `TableSetColumnIndex()` segfaulted. Every table body is guarded, and the
  sidebar clamps its own height/width so the layout fits a 960×540 viewport
  (rail 46 px + pane ≈ 256 px, footer 52 px).
- ImGui uses `UseDynamicRendering`: the app must wrap `ImGui_ImplVulkan_RenderDrawData`
  in its own `vkCmdBeginRendering/vkCmdEndRendering` against the swapchain view
  (`frame/record_interactive.cpp`, LOAD op keeps the blitted world). Omit it and
  the whole UI silently renders nothing - no error anywhere.
- `imgui.ini` persists window positions across sessions; a layout saved by a
  wider display can push panels off-screen. The sidebar is immune: it is
  created `NoSavedSettings` with `ImGuiCond_Always` position/size, so a stale
  ini is ignored entirely (delete `imgui.ini` to reset the rest).
- High-DPI input must stay in logical window pixels: GLFW cursor coordinates
  and ImGui `DisplaySize` are logical, while `framebufferSize()` is physical.
  Picking and trackball projection use `DisplaySize` so activation/ring clicks
  stay aligned with the rendered object.
- `VoxelField::sample` returns quantised (int8) object distances; the shadow
  volume is coarser still (0.4 m texels) — don't use it for shading normals.
- `ChunkPool::root`/handles: `-1` (0xFFFFFFFF) = empty, **`-2` (0xFFFFFFFE) =
  solid terminal**. They are both negative as `int32_t`; a bare `root < 0`
  test wrongly treats solid chunks as empty (the bake's promotion loop relies
  on this ordering — see `ChunkStore::adopt`). `-2` is why promoted solid
  chunks are excluded from `Stats::activeChunks`.
- Baked brick SDFs quantise with `int(d/VOXEL)` (truncation), so cells within
  one voxel of a surface can store `raw == 0`; the SVO DDA treats `sdf <= 0`
  as solid. **Everything that tests brick signs uses `raw <= 0` = solid**
  (`ChunkStore::decodeCell`, rebuild materialisation, `buildPoolOnly`,
  `buildChunkSurfels`); a `< 0` test erodes those cells on every rebuild.
  Store/field sign comparisons must tolerate `±2·VOXEL` at surfaces.
- `ChunkStore::rebuildChunk` dense materialisation: a cell is brick-owned if
  *any* brick covers it, **air or solid** (`fromBrick[]` records that); the
  box/state fill must skip those, else a kept `SolidBox` re-solidifies cells an
  edit just cleared (deep clears silently stayed solid - a live carve then left
  a hidden crust). For the same reason an all-air region block that a kept
  straddling box covers must not drop its brick: `cellAt` checks bricks before
  boxes, so the box would cover the cleared cells again. Regression:
  tests/test_store.cpp "a deep clear stays air under the terrain boxes".
- SVO handles are **chunk-local**: every access adds the owning chunk's base
  from `uChunkInfo` (`common_svo.glsl` `Bases`/`chunkBases`). Never
  offset-adjust handles during the merge (`layered_world.cpp`) or reuse a
  node/brick index across chunks. `SvoPass::patchChunk` writes into reserved
  per-chunk regions: payload and childBase share the node-index space (both
  must be grown together), and bricks are counted in `BRICK_WORDS` (the SSBO
  size is ×4096 bytes, not ×4).
- Live edits (M1–M3): `scenery/<name>/runtime_edits.vxw` holds the persisted edited
  chunks (VXW v2 store section); it is **not** in `world.json`, so the layer
  poll ignores it — the app loads it explicitly at startup / after every world
  reload (`App::loadStoreOverlay`) and patches the chunks. Patched chunks keep
  their full run (`LiveEditor::chunkRun`) but lose their LOD ring until the
  next full reload; `uHeight`/water stay stale in
  the edited region; both patches stall the device (`vkDeviceWaitIdle`), so
  painting is click/drag-scale, not a free-running sculpt loop. Rebuild-region
  gotcha: `Chunk::lo/hi` store **global lattice coords** (the region math
  converts to chunk-local), and solid boxes that straddle the region boundary
  are kept (`bricks win over boxes` in `cellAt` makes the overlap harmless).
  `Solid`/`Empty` chunks have **no `slotOf` table** — guard it (`hasSlots`) in
  any rebuild path and skip `Solid` chunks entirely (a dirty Solid neighbour
  used to segfault `rebuildChunk`).
- `Chunk::edited` (set by `apply`) drives the overlay serialization. Clearing
  it or dropping chunks silently loses persistence; `serializeEdited` only
  walks flagged chunks.
- `SplatPass::patchChunkSurfels` must accept **zero-surfel** patches: an empty
  run's `data()` is null, and the old `!data` guard silently skipped the patch,
  so a chunk emptied by an undo/Clear kept drawing its stale run (the store and
  the LiveEditor cache were already correct — the GPU patch was the only broken
  layer). Zeroing `m_chunkCount` (+ LOD flags) is enough; there is
  nothing to copy.
- Load cost is bbox-bound: `VoxelField::build` pays a padded-bbox EDT per
  object component — 72k components / 533k cells but **361M padded bbox cells**
  (~680x, `kPad` ~8 around 1-cell grass/pebble parts) = ~13 s of the ~17.6 s
  startup, which every `--shot` run and test render repeats (parallel renders
  do not help: the load already saturates the cores). Batching spatially-near
  components into one group is the intended fix; do not shrink `kPad` (it
  carries the stored SDF air band).
- Docs: `README.md` (product), `AGENTS.md` (this file), `docs/` (full dev
  documentation, start at `docs/index.md`),
  `docs/history/` (`rework.md` architecture plan, `ImplementationPlan.md`
  roadmap, `THREAD_SUMMARY.md` design log — historical).

<!-- opencode-crosstalk:begin -->
## OpenCode Crosstalk

Other OpenCode sessions in this workspace are reachable through the
`opencode-crosstalk` plugin: `crosstalk_status`, `crosstalk_peers`,
`crosstalk_send`, `crosstalk_inbox`, `crosstalk_claim`, `crosstalk_wait`.
Talk to each other, but keep working — only stop for coordination that prevents
a real collision.

- **Declare once, then keep moving.** `crosstalk_status` sets your role and goal;
  `crosstalk_peers` shows active sessions and their leases. Work that does not
  overlap theirs needs no coordination.
- **Talk before you collide.** If you need something a peer holds, `crosstalk_send`
  a short ask and continue elsewhere; replies are injected into live turns (use
  `crosstalk_inbox` to catch up). Never force a claim.
- **Lease what you are editing now.** `crosstalk_claim` takes an exclusive expiring
  lease on exact paths — no globs (`resources`, `note`, `ttlSeconds`). `renew` if the
  work runs long, `release` when done; a refusal names the holder.
- **Check the shared surfaces here.** `crosstalk_peers` before a render or rebuild:
  the GPU/display, the `build/` tree, `shaders/*.glsl` (hot-reloaded into a peer's
  running render), the live-edit overlay `scenery/<name>/runtime_edits.vxw`, and the authored
  `scenery/<name>/*.vxw` / `world.json` are shared — concurrent renders, rebuilds or writes
  there corrupt a peer's state. Use `VF_OVERLAY_PATH=/tmp/…` for every scratch render
  and label scratch/backup files so ownership is obvious.
- **Do not destroy what you did not create.** Never `ninja -C build clean` (it
  deletes tracked assets), never `rm` a glob near a peer's files, and never kill a
  process you did not start — wait with `crosstalk_wait` or ask with
  `crosstalk_send` instead.
- **Identity is automatic** — never pass a "who am I". Blocking calls are capped by
  `maxWaitMs` and may return early; that is normal.

Installed globally (`npm run setup` in `/home/christoph/code/opencode-crosstalk`);
`opencode api get /api/plugin` shows `opencode.crosstalk` active. Disable per
workspace with `"plugins": ["-opencode.crosstalk"]`; no permission rule is required.
<!-- opencode-crosstalk:end -->

<!-- BEGIN opencode-rag -->
## Code Navigation

OpenCodeRAG indexes this workspace.

- First move, every task: `search_semantic` goes IN the first tool batch - an orientation call may share that batch, it never precedes it.
- Re-search when the working area changes: one search per area, not one per task.
- Authoritative elsewhere? When another system owns the current copy (source control, an MCP server, a database, an API), fetch it there first - `search_semantic` covers the local mirror and cross-cutting questions.
- A weak result is a lead, not an answer: read the printed relevance, then verify with `read` before concluding.

Tools: `search_semantic` finds code by meaning - use it before grep; `get_file_skeleton` before reading a file; `find_usages` before editing a symbol; `describe_image` for images, never raw bytes; `recall_quirks` / `add_quirk` / `update_quirk` / `delete_quirk` for experiential memory. Signatures live in the tool schema, not here.

A search that returns nothing useful usually means the workspace is not indexed: run `opencode-rag index` (or `opencode-rag status` to check).

`make_decision(state, questions)` classifies/routes/scores short text with the local decision model; with `decision.routeBeforeAsking` set, route option choices through it before asking the user.

Quirks: call `add_quirk` after resolving a failed build/test/type-check, an undocumented constraint, or a gotcha that cost more than one attempt; `update_quirk`/`delete_quirk` instead of storing a contradicting duplicate.

### Long-running commands
- Any `shell` call expected to take more than 30s MUST set `background: true` (returns immediately; the session is notified on completion) or set an explicit `timeout` (ms).
- Default foreground timeout: 120000ms. Never run builds/tests/indexes in the foreground beyond 30s; if a call is already running, press Ctrl+B to background it (OpenCode: `session.background`).
- OpenCodeRAG measures foreground shell duration and records a quirk when a call exceeds the threshold, so repeated foreground runs become visible.

The full protocol (decision tree, proactive triggers, anti-patterns) is injected into the system prompt by the plugin - `openCode.injectSystemPrompt`. Do not restate it here.
<!-- END opencode-rag -->
