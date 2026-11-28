# Castaway (first game on VoxelForge) Implementation Plan

> **For agentic workers:** executed inline (superpowers:executing-plans) in the
> worktree `voxelforge-castaway`, branch
> `feature/castaway-game`. Steps use checkbox (`- [ ]`) syntax.

**Goal:** `./play.sh` starts a first-person game on LighthouseIsle that can be
finished on foot: explore, collect items, dig up buried fuel, light the beacon.

**Architecture:** Pure game logic (JSON, data, player physics, quest state, dig
rules, sound synthesis) lives in a new `vf_game` static library under
`src/game/` and `src/audio/`, unit-tested without a GPU. A thin App binding in
`src/app/game/` connects it to the engine's existing collision oracle, picking,
live-edit stamp, micro objects, lights and overlay saving. Everything specific
to the isle is data in `scenery/LighthouseIsle/game.json`.

**Tech Stack:** C++20, existing Vulkan renderer, GLFW, ImGui draw lists,
miniaudio 0.11 (FetchContent), doctest, Python 3 gate.

## Game design

You wash ashore at night's edge. A ship passes tonight; light the lighthouse.

| # | Step | Where | Grants / effect |
|---|---|---|---|
| 1 | Find your backpack | near the jetty | `dig` (folding spade) |
| 2 | Take the compass | on the way west | `compass` (HUD bearing to goal) |
| 3 | Listen to the radio | cottage | message: fuel is buried at the marked spot |
| 4 | Take the torch | barn | `torch` (light, key `L`) |
| 5 | Dig up the gas can | beach, under a painted cross | item `gascan` |
| 6 | Fill the generator | lighthouse base | beacon lights, night falls, win |

Controls: `WASD` walk, mouse look, `Shift` run, `Space` jump/swim, `E` use,
left mouse dig, `L` torch, `Esc` pause. Gamepad: not in this plan.

## Global Constraints

- No material id, position, layer name or file name of a scenery in C++/GLSL;
  all of it comes from `game.json`.
- Do not edit `scenery/*/world.json` (uncommitted user edits exist in the main
  checkout) or any authored `.vxw`.
- Game mode never reads or writes `runtime_edits.vxw` or `world.json`. Its
  terrain edits go to `<saveDir>/edits.vxw`, its state to `<saveDir>/save.json`.
  `saveDir` = `$VF_SAVE_DIR`, else `<scenery>/saves/slot1` (gitignored).
- Save files are written temp+rename; a replaced or unreadable save is moved
  aside, never deleted.
- Editor mode behaves exactly as before when `--game` is absent.
- New `.cpp` files are listed explicitly in `CMakeLists.txt`.
- Dependencies come only through FetchContent. No downloaded assets: sounds are
  synthesised.
- Tests run by group only. Headless runs use `VF_SAVE_DIR`/`VF_OVERLAY_PATH`
  in a temp dir.
- Docs: new page `docs/game.md` plus an `AGENTS.md` section. `README.md` and
  the other `docs/` pages have uncommitted rewrites in main: leave them alone.
- No commit or push unless the user asks.

## Review Focus

1. A game session damaging editor data (overlay, manifest) → byte-identical
   after play. Pinned by `tests/game_check.py`.
2. Quit mid-quest and resume → collected items stay gone, holes stay, position
   restored. Pinned by `game_check.py` (two runs, one save dir).
3. Corrupt `save.json` or invalid `game.json` → clear error; bad save moved
   aside, new game starts. Unit tests.
4. Frame hitch or spawn inside geometry → no falling through floors; unstuck or
   respawn. Unit tests on the player.
5. Digging buildings, or picking items through walls → refused. Unit tests (dig),
   script step (occlusion).

## File structure

```
src/game/json.{hpp,cpp}        small DOM JSON reader/writer
src/game/game_data.{hpp,cpp}   game.json model + validation
src/game/player.{hpp,cpp}      walking/jumping/swimming body
src/game/game_state.{hpp,cpp}  flags, inventory, objectives, save/load
src/game/dig.{hpp,cpp}         which cells a spade stroke removes / paints
src/audio/synth.{hpp,cpp}      procedural sound buffers (pure)
src/audio/audio_engine.{hpp,cpp}  miniaudio device + mixer (in the app only)
src/app/game/game_mode.cpp     App binding: init, per-frame update, effects
src/app/game/game_hud.cpp      crosshair, prompts, objectives, menus
src/app/game/game_script.cpp   scripted headless playthrough
src/app/game/game_runtime.hpp  GameRuntime struct held by App
scenery/LighthouseIsle/game.json
tests/test_game_*.cpp, tests/game_check.py, tests/game/castaway.script
play.sh, docs/game.md
```

Engine files touched: `CMakeLists.txt`, `src/app/cli/args.{hpp,cpp}`,
`src/app/app.hpp`, `src/app/frame/run.cpp`, `src/app/ui/sidebar.cpp`,
`src/app/world/{store_overlay.{hpp,cpp},micro_objects.cpp}`,
`src/app/rhi/surface.cpp`, `src/app/edit/live_edit.cpp`,
`src/render/micro_svo_pass.cpp`, `shaders/micro_rig.glsl` (+ its max-worlds
constant), `.gitignore`, `AGENTS.md`.

---

### Task 1: Library, JSON and game data

**Produces** (`namespace vf::game`):
- `struct Json` with `static bool parse(const std::string&, Json& out, std::string& err)`,
  `const Json* find(const char* key) const`, `double num(double def) const`,
  `std::string str(const std::string& def) const`, `bool boolean(bool def) const`,
  `items()` (array), `members()` (object), `std::string dump() const`.
- `struct GameData` (title, intro, spawnPos, spawnYawDeg, `PlayerParams player`,
  reach, digDiameter, `surfaces`, `props`, `items`, `interactables`, `regions`,
  `marks`, `objectives`);
  `bool parseGameData(const std::string& text, GameData& out, std::string& err)`;
  `bool loadGameData(const std::string& path, GameData& out, std::string& err)`.

- [x] Tests `tests/test_game_data.cpp`: parses nested JSON with comments and
      escapes; rejects truncated input with an error; round-trips `dump`;
      minimal game.json parses with defaults; item referencing unknown prop,
      interactable referencing unknown region, duplicate id, missing spawn each
      fail with a message naming the id.
- [x] Add `vf_game` to CMake, link into `vf_tests`; run, see failures.
- [x] Implement; `ninja -C build vf_tests && ./build/vf_tests --source-file=*test_game*` passes.

### Task 2: Player body

**Produces:** `PlayerParams {height 1.7, radius 0.25, eye 1.6, walkSpeed 3.0,
runSpeed 5.5, jumpSpeed 4.8, gravity 14, stepHeight 0.45, waterLevel -0.9}`,
`PlayerInput {glm::vec2 move; bool run, jump; float yaw}`,
`struct Player {pos (feet), vel, onGround, inWater; void step(const vf::voxel::SolidTest&, const PlayerInput&, const PlayerParams&, float dt); glm::vec3 eye(const PlayerParams&) const;}`,
`bool boxBlocked(const SolidTest&, glm::vec3 feet, float radius, float height)`.

Collision samples the centres of all 0.1 m cells overlapping the body box;
movement is substepped to at most 0.05 m and resolved per axis.

- [x] Tests `tests/test_game_player.cpp` with analytic `SolidTest`s: falls and
      rests on a floor; stops at a wall and slides along it; climbs a 0.4 m
      step, not a 0.6 m one; jumps about 0.8 m; a 0.1 m floor survives a 0.5 s
      hitch; floats in water with the eye above the surface; embedded start is
      pushed up and out; no step-up while airborne.
- [x] Implement; tests pass.

### Task 3: Quest state, saves, dig rules

**Produces:**
- `struct GameState {std::set<std::string> flags; std::vector<std::string> inventory; std::set<std::string> abilities; std::map<std::string,int> resources; bool torchOn; glm::vec3 pos; float yaw, pitch;}`
  with `bool collect(const GameData&, const std::string& itemId, std::vector<Effect>& out)`,
  `InteractResult interact(const GameData&, const std::string& id, std::vector<Effect>& out)`
  (`Done`, `Missing`, `AlreadyDone`), `int objectiveIndex(const GameData&) const`,
  `std::string toJson() const`, `bool fromJson(const std::string&)`.
- `bool saveGame(const std::string& dir, const GameState&)`,
  `LoadResult loadGame(const std::string& dir, GameState&)` (`Loaded`, `None`, `Corrupt`),
  `void retireSave(const std::string& dir, const char* tag)`.
- `DigPlan planDig(const CellQuery&, glm::ivec3 center, float radiusM, const std::set<int>& diggable)`
  → cells to clear, removed count per material, refused count; never object cells.
- `std::vector<glm::ivec3> planCross(const CellQuery&, glm::ivec3 center, int halfLen)`
  → top surface cells along an X, for paint marks.

- [x] Tests `tests/test_game_state.cpp`, `tests/test_game_dig.cpp`: pickup grants
      ability once; interact without requirement returns `Missing`; objective
      advances; save round-trip; corrupt save reports `Corrupt` and is retired;
      dig removes only diggable terrain, counts by material; cross follows slope.
- [x] Implement; tests pass.

### Task 4: Engine seams

- [x] `--game` and `--new-game` in `Args`; test in `tests/test_app_cli_ui.cpp`.
- [x] `setOverlayPathOverride(path)` in `store_overlay`, consulted first.
- [x] `App::m_extraMicroLayers` appended by `loadMicroObjects`.
- [x] Micro world cap 16 → 32 (C++ and shader), checked against
      `maxUniformBufferRange`. HEAD's isle already uses 15.
- [x] `App::m_baseLights` captured wherever the light UBO is uploaded.
- [x] `ninja -C build`; `test-app`, `test-micro` pass.

### Task 5: Game mode binding

- [x] `GameRuntime m_game;` in App; init before the first world/micro load:
      load `game.json`, resolve save dir, set the overlay override, load or
      create state, inject uncollected props (`pos` in game.json is the base
      centre).
- [x] Frame loop: in game mode `updateGame(dt)` replaces `updateCamera`,
      `processInput`, brush preview and editor hotkeys. Physics waits while the
      world is loading or reloading.
- [x] Solidity: `App::solidAt` restricted to nearby micro objects.
- [x] Use (`E`): crosshair ray against world and micro; items need line of
      sight; interactables by distance and facing.
- [x] Dig: `planDig` → `commitStoreEdits` → `finishStroke` → `queueOverlaySave`.
- [x] Effects: flag, message, sound, paint region, sun night, win. New game
      paints beacon regions to their unlit material and paints the marks.
- [x] Torch light prepended to the base light UBO while on.
- [x] Autosave after pickups, digs, interactions, pause and quit.

### Task 6: HUD and menus

- [x] `drawGameHud` replaces sidebar and editor overlays: crosshair, prompt,
      objective, compass bearing, inventory, message box, pause menu (Resume,
      New game, Quit), intro and win panels. Mouse is captured while playing.
- [x] Verify with `VF_HUD_SHOT` from a visible run.
- [ ] Hand playtest with real mouse and keyboard (not automatable here).

### Task 7: Audio

- [x] Tests `tests/test_game_audio.cpp`: every named sound is non-silent, within
      [-1, 1], ambience loops without a jump.
- [x] `synth` (footsteps per surface, jump/land, pickup, dig, radio, generator,
      horn, ocean ambience) and `AudioEngine` (miniaudio). Failure to open a
      device only logs. Off when headless or `VF_NO_AUDIO`.

### Task 8: Content

- [x] `scenery/LighthouseIsle/game.json`: probe ground heights for spawn, props,
      buried can, generator and beacon box; check each prop with `--shot`.
- [x] `play.sh`.

### Task 9: Gate, group and docs

- [x] `game_script.cpp`: `VF_GAME_SCRIPT=file` with `VF_FIXED_DT`; commands
      `walk`, `teleport`, `lookat`, `use`, `dig`, `expect`, `wait`, `shot`;
      logs `game script: PASS|FAIL`, exit code follows.
- [x] `tests/game/castaway.script` plays the whole quest on foot; a second
      script checks resume.
- [x] `tests/game_check.py` runs both with a temp save dir and asserts
      `git status --porcelain scenery/` is unchanged.
- [x] CMake group `test-game`; `docs/game.md`; `AGENTS.md` section and group
      list; `.gitignore` entry.
- [x] Run `test-game`, `test-unit`, `test-app`, `test-micro`, `test-store`,
      `test-visual`; report results as they are.

## Not in this plan

| Item from the earlier list | Why not now |
|---|---|
| Creature AI (follow, flee, herd) | the isle has no creatures and the quest needs none |
| Falling/settling physics | nothing in the quest depends on it |
| Bigger or streamed worlds | the isle fits in 102.4 m |
| Gamepad | cannot be verified without hardware |
| Packaged release builds | needs a target platform decision |
| AI game master | separate design (live authoring during play) |

## Deviations found while implementing

- **Beacon.** The lantern's glowing glass is encased in a solid shell, so it
  never lit, with or without the game. The three `regions` paint bands of the
  shell instead.
- **Engine bug fixed** (`src/voxel/layered_world.cpp`): water cells within one
  voxel of the bed encoded distance 0 (solid) with the emissive water-marker
  material, which glowed after any live edit near a shore.
- **Marks** gained `shape: "disk"` and `width`: a bare cross was hidden by grass.
- **Item glint** in the HUD: the compass is 16 cm and was hard to find.
- **Self-healing** added: a body inside geometry is lifted out; a save without
  its terrain file gets the marks and lamp state repainted.
- **Lamp light after a rebuild** (`world_layers.cpp`, `game_mode.cpp`): lights
  were derived before the saved edits returned; game mode derives them again.
  The editor still has that order.
- Added script commands `pause`, `newgame`, `expect solid|air|material|nodig`
  and the `VF_AUDIO_VOLUME` variable.

## Test results (2026-11-28)

Passing: `test-game`, `test-unit`, `test-app`, `test-world`, `test-store`,
`test-fog`. Failing identically on untouched HEAD 4bd60b2: `visual_check`,
`fast_visual_check` (layer ownership colour), `micro_check` (vase shadow),
`fur_check`, `preview_check` (smooth tint), `live_edit_check` (object smooth /
undo). Splat renders are identical to HEAD; the SVO reference differs only in a
few waterline pixels.
