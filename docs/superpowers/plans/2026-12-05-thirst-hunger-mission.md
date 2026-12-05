# Thirst, Hunger and the Well: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A day-long Castaway story with thirst and hunger, a well the player builds, a coconut climbed for, a cottage kitchen, moving shadows, and the lighthouse at dusk.

**Architecture:** Rules stay GPU-free in `src/game/` (unit-tested); `src/app/game/` applies their results to the world; the story's data stays in `game.json`. Moving shadows are proven by a spike before anything depends on them.

**Tech Stack:** C++20, Vulkan 1.3 GLSL, doctest (`tests/test_game_*.cpp`), game script (`tests/game/smoke.script`), Python scenery tools.

**Spec:** `docs/superpowers/specs/2026-12-05-thirst-hunger-mission-design.md`

## Global Constraints
- Never `ninja clean`; scratch runs use `VF_OVERLAY_PATH` and `VF_NO_AUDIO=1`; keep the game muted.
- Tree/object scripts: afterwards compare `world.json` with a saved copy (writers round positions).
- No material ids or positions hard-coded in C++/GLSL: they come from `game.json` / `world.json`.
- Grass and small plants are never voxel geometry.
- No new game launches in tests; extend `smoke.script`; no new test over about a second.
- Micro-object slots are nearly full: new things are few, combined objects.
- Commit only when the owner asks. The tree already holds uncommitted work; "checkpoint" below means run the tests and report, `git add` nothing.
- Test commands: `ninja -C build && ./build/vf_tests --test-case="game*"`; full: `ninja -C build check`.

## Review Focus
1. Player stands in the hole when the wall is laid: must never be walled in or buried (Task 6).
2. Save/quit while halfway: stones carried, rings laid, meters and clock come back exactly (Tasks 3, 5, 6).
3. Meter runs out while climbing, in a menu or in a note panel: paused in panels; game over cleanly drops the climb (Tasks 3, 8).
4. Hole dug on grass over rock or by the shore that never reaches water, or reaches it on sand: a clear hint, no dead end (Task 6).
5. Dug-away support: coconut palm or pickaxe spot undermined by digging: items stay reachable (Tasks 5, 8).

---

### Task 1: Spike: can shadows follow the sun cheaply? (throwaway)
**Files:** throwaway edits to `shaders/splat.frag`, `shaders/common_splat.glsl`; result written into the spec.
- [ ] Save before-pictures: barn camera of `tools/isle_barn.py` docstring and the saved user view, sun at load.
- [ ] Replace the baked sun term with `softShadowSplat` per pixel, only to judge **quality**; render the same views. Note what the 0.4 m `uObjVol` loses (barn dapple, shade voxels, rails).
- [ ] If too coarse, check whether the voxel octree pools can be bound in splat mode and try an exact march the same way.
- [ ] Measure GPU time per frame (ask the owner first), and estimate the amortised cost: surfels in range / surfels relit per frame.
- [ ] Write findings and a chosen occluder into the spec; revert the throwaway edits (`git diff` of the two files equals before).
- [ ] **Stop. Show the owner the pictures and numbers; Task 2 needs their yes.**

### Task 2: Sun visibility refreshed on the GPU
**Files:** Create `shaders/sun_relight.comp`, `src/render/relight_pass.{hpp,cpp}`; modify `CMakeLists.txt`, `shaders/common_surfel.glsl`, `shaders/splat.frag`, `shaders/splat_tile_render.comp`, `src/app/frame/record_interactive.cpp`.
**Produces:** `RelightPass::record(VkCommandBuffer, const RaymarchPush&, glm::vec3 sunDir)`; a buffer parallel to the surfel buffer holding `vec2(oldVisibility, newVisibility)` and a per-chunk blend.
- [ ] Add a test in `tests/test_shader_rules.cpp`: both surfel shaders read sun visibility through one function in `common_surfel.glsl`.
- [ ] Implement: start a sweep when the sun has turned more than 3 degrees; relight a fixed surfel budget per frame, nearest chunks first; blend over 2 s. The budget comes from Task 1.
- [ ] Newly baked chunks (digging, building) start from their baked value.
- [ ] Check leaf cards, grass and micro objects with the sun at 07:00, 12:00, 17:45; fix or record each.
- [ ] Verify: `--sun` changed at run time moves the barn shadow with no reload line in the log; `ninja -C build check`. Checkpoint.

### Task 3: Thirst, hunger, game over
**Files:** Modify `src/game/game_data.{hpp,cpp}`, `src/game/game_state.{hpp,cpp}`, `src/app/game/game_mode.cpp`, `game_hud.cpp`, `game_script.cpp`, `docs/game.md`; tests `tests/test_game_state.cpp`, `test_game_data.cpp`.
**Produces:**
- `struct NeedsDef { bool enabled; float thirstMinutes = 18, hungerMinutes = 25, refillMinutes = 20; }` from `game.json` key `needs`.
- `GameState::thirst, hunger` (1 = full, 0 = dead), `void advanceNeeds(const NeedsDef&, float seconds)`, `bool dead() const`, `bool weak() const` (either < 0.1).
- Effects `{"drink": ""}`, `{"eat": ""}` refill to 1 with the `refillMinutes` rate.
- [ ] Tests first: `"needs: thirst empties after 18 minutes"`, `"needs: a drink lasts 20 minutes"`, `"needs: save and load keep both meters"`, `"needs: weak under a tenth"`. Run, see them fail.
- [ ] Implement; advance only while playing (not in menus, notes, resting).
- [ ] HUD: two bars; messages at 1/3 and 1/10; below 1/10 no running or climbing, view dimmed.
- [ ] Game over panel with the cause; "Try again" calls `retireSave(dir, "died")` and `GameState::newGame` (day one, `spawn` on the beach).
- [ ] Script verbs `needs <thirst> <hunger>`, `expect dead`. Verify, checkpoint.

### Task 4: Morning start, dusk hold, resting
**Files:** `game_data.*`, `game_state.*`, `game_mode.cpp`, `game.json`; tests as Task 3.
**Produces:** `InteractDef::needsDusk` (bool, json `"dusk": true`), `bool GameState::isDusk(const ClockDef&) const` (clock >= stop - 0.25 h), `void GameState::restUntilDusk(const ClockDef&)` (no meter drain).
- [ ] Failing tests: generator interaction at 12:00 returns `Missing`; after `restUntilDusk` it returns `Done`; resting leaves meters unchanged.
- [ ] `clock`: start `07:00`, stop `17:45`, `secondsPerMinute` 3. Generator gets `"dusk": true`; early use offers "Rest until dusk".
- [ ] Rewrite objective and voice texts that assume evening. Verify, checkpoint.

### Task 5: Pickaxe and stones
**Files:** `game_data.*`, `game_state.*`, new `src/game/quarry.{hpp,cpp}`, `game_mode.cpp`, `game.json`, `tools/isle_micro.py` (pickaxe), `CMakeLists.txt`; test `tests/test_game_dig.cpp`.
**Produces:** ability `"pick"`; `game.json` `"quarry": {"mats":[35], "strikes":3, "need":12}`; `bool strikeRock(QuarryState&, const QuarryDef&, int mat)` returning true when a stone is gained; `GameState::stones`.
- [ ] Failing tests: three strikes on 35 give one stone; other materials give none; stones cap at `need` and survive save/load.
- [ ] Pickaxe item at the volcano's foot; left button strikes when aiming at quarry rock, otherwise the spade digs. HUD shows `stones n/12`. Verify, checkpoint.

### Task 6: The well
**Files:** new `src/game/well.{hpp,cpp}`; `game_mode.cpp`, `game_state.*`; test new `tests/test_game_well.cpp`.
**Produces:** `game.json` `"well": {"ground":[0,1,8,2], "sand":[3,22,7], "radius":0.5, "stone":20, "waterLevel":-0.9, "rings":4}`;
`std::optional<WellSite> findWellSite(const CellQuery&, glm::ivec3 digCentre, const WellDef&)`;
`std::vector<glm::ivec3> planRing(const WellSite&, int ring)`; `GameState::wellCentre, wellRings`.
- [ ] Failing tests: pit to below -0.9 on grass is a site; the same on sand is not; a shallow pit is not; four rings with 3 stones each; ring cells never intersect a given player box.
- [ ] A site exists when the column under the dig is open down to `waterLevel` and the original surface was grass (remember the first material dug there).
- [ ] `E` lays a ring as `StoreEdit::Mode::Set` (mat `stone`) through `gameCommit`; refuse while the player box overlaps ("Climb out first").
- [ ] No trap: while in a pit deeper than a jump, holding jump against the wall climbs out (reuse Task 8's climb).
- [ ] Look into a real pit: no waves or foam; if there are, record and ask. Save, quit, reload: wall still there. Hints for sand and for "dig deeper". Verify, checkpoint.

### Task 7: Bottle and drinking
**Files:** `game_mode.cpp`, `game_data.*`, `game.json`, `tools/isle_micro.py` (bottle).
**Consumes:** `wellRings`, effect `drink`.
**Produces:** flags `item:bottle`, `done:drink`; `GameState::bottleFull`; key `Q` drinks.
- [ ] Failing state tests: filling needs bottle and finished well; drinking empties it and refills thirst.
- [ ] `E` on the finished well fills; `Q` or the kitchen table drinks. Verify, checkpoint.

### Task 8: Coconut palm and climbing
**Files:** `tools/isle_trees.py`, `tools/isle_trees.txt` (kind `coconut`, two palms on the north side of the south beach), `src/game/player.{hpp,cpp}`, `game_data.*`, `game_mode.cpp`; test `tests/test_game_player.cpp`.
**Produces:** `struct Climbable { glm::vec3 base; float height; float radius; }` from `game.json` `climbables[]`; `PlayerInput::climb` (-1..1); `Player::climbing`.
- [ ] Failing tests: forward at the trunk rises, back descends, top stops at `height`; leaving drops without harm; `weak` blocks climbing.
- [ ] Palm generator: slim leaning-free trunk, long drooping fronds, coconuts as props at the crown. Keep palms off walked paths. Verify the playthrough still passes, checkpoint.

### Task 9: Open and eat the coconut
**Files:** `game.json`, `tools/isle_micro.py`, `game_mode.cpp`.
**Consumes:** abilities `pick`, effect `eat`, climbing.
- [ ] Failing test: interaction `open_coconut` needs `item:coconut` and `item:pickaxe`, gives `eat`.
- [ ] `E` picks at the top; strike it on the ground or the table. A new coconut hangs again after `refillMinutes`. Verify, checkpoint.

### Task 10: Cottage kitchen
**Files:** `tools/isle_cottage.py` (stove under the chimney side, worktop, shelves, pots, jugs, water barrel as at most 2 micro objects), `game.json` (table: eat/drink; barrel: store one bottle filled at the well; bottle prop).
- [ ] Render before/after; walk door to bed, cassette and table; `world.json` diff limited to the new layers. Verify, checkpoint.

### Task 11: Story, sound, end-to-end
**Files:** `game.json` (objectives in order: backpack; well site; pickaxe; 12 stones; wall; bottle; drink; coconut; eat; then today's story), `audio/lines.json` + `tools/make_voices.py`, `tests/game/smoke.script`, `docs/game.md`, `docs/lighthouse_isle.md`.
- [ ] Extend the script: drink, eat, dusk refusal, rest, win; one `expect dead` then restart.
- [ ] Bump the save version so old saves are moved aside.
- [ ] Play it through by hand; tune meter times. Build and try the phone controls. `ninja -C build check`. Add screenshots to the existing page. Report.
