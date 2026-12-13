# Game mode

`--game` turns Voxelforge into a first-person game defined by data in the
scenery folder. The first game is **Castaway** on LighthouseIsle.

```sh
./play.sh               # build if needed, continue or start the game
./play.sh --new-game    # set the current save aside and start over
./play.sh --windowed    # stay in a window
```

## Playing

The game opens on the main menu (continue or start, new game, options, quit)
in fullscreen.

![Castaway's main menu over the island in the evening](images/castaway_title.jpg)

| Input | What it does |
|---|---|
| `W` `A` `S` `D` or arrows | walk |
| mouse | look |
| `Shift` | run |
| `Space` | jump; swim up in water; held in a deep pit, climb out |
| `C` or `Ctrl` (held) | dive: in deep water the head goes under, and forward swims where you look (down to the sea bed, up to the surface); let go and you drift up. The breath lasts 45 s (the **Air** meter with its bubbles shows below the clock while it is not full); out of air he strikes for the surface, gasps, and is fine. Nothing drowns |
| (steps and stairs) | climbed by walking; the view glides after the body instead of jumping a step at a time |
| `E` or `Enter` | use: pick up, operate |
| left mouse button (held) | use the tool in your hand: the spade digs soft ground, the pickaxe also digs into rock and breaks stones loose, the axe chops logs at a chopping block. Your own arms take the tool in both hands for a blow, and a round of wood on the block splits when the blade arrives; between blows the tool hangs in your right hand, seen by looking down |
| `1`-`9`, mouse wheel | take a tool in hand (the tools you carry, in the order you found them; the one in your hand is lit in the bar at the bottom); the same number again, or the same tool in the bag, puts it away and frees your hands |
| `J` | the mission book: the missions you have opened, the steps done and the one to do now; **Follow this mission** puts its step first on the screen (also **Mission book** in the bag) |
| `I` or `Tab` | the bag: your tools (click one to take it in hand), what you carry, and buttons for **Drink**, **Eat** and the torch |
| `L` | torch, once you have one (held in your left hand while it burns) |
| `Q` | drink from the full bottle |
| `F` | break open a coconut with the pickaxe (held up in your left hand) and eat it; at a burning fire, grill a corn cob and eat it (also **Eat** in the bag) |
| `W` / `S` at a coconut palm | climb up and down; `Space` lets go |
| `Esc` | pause menu: resume, options, main menu, return to the start, new game, quit |
| `F11` | fullscreen on or off |
| `F12` | screenshot: a PNG in your pictures folder under `Voxelforge` (also works in the editor) |

**Gamepad.** An Xbox-style pad works alongside keyboard and mouse: left stick walk
(a little tilt is a slow walk), right stick look, `A` jump and swim up, `B` dive,
`X` use, `Y` the bag, right trigger work the tool, left trigger or a click of the
left stick run, the bumpers change tools, `Start` pause, `Back` the mission book,
and the d-pad has the torch (up), a drink (down) and a meal (left). In the menus the
d-pad or left stick move the highlight, `A` chooses and `B` goes back.

**The interface** is drawn in a dark-wood and parchment style with gold trim and serif type
(Noto Serif, `assets/fonts`, SIL Open Font License): a quest scroll top left that shows the
step of the mission you follow, the hour and the two needs top right (the needs also show a
mark when they run low, not only a colour), the compass, a tool bar with the pictures of the
tools, the torch and the bottle, prompts with a key cap, and message banners. The bag, the
mission book and the pause, options and win screens use the same plaques and slots. Every size
follows the screen height (one unit is 1/1080 of it), so the interface grows and shrinks with
the window. Items name their picture with `icon` in `game.json` (see below).

**Options** has three pages. Changes apply at once and are remembered.

| Page | Contents |
|---|---|
| Picture | fullscreen, renderer, resolution, surfel size, quality (low, medium, high), single rendering switches (shadows, ambient occlusion, contact shading, reflections, surface detail, grass and leaves, grass shadows, smooth edges, mist, motion blur, depth of field, animal fur) and brightness. The collapsed "Fur coat" section adds density, strand length and opacity (defaults: 5 / cell, 40 mm, 0.9) |
| Time | the time of day: follow the story (default) or pick any time. It changes the look only; the story's day goes on as before |
| Sound | music, effects and voice volume, the music track, and 3D audio for headphones ([Sound](#sound)) |

**Resolution** is how many pixels the 3D view is drawn with, as a share of the
screen's width and height: 0.2, 0.25, 0.35, 0.5, 0.75 or 1 (the slider shows the
resulting size). The picture is scaled to the screen; menus and text stay at full
resolution. Lower is faster and blurrier. The default is 1. It takes effect when
you let go of the slider, and the quality presets leave it alone.
`VF_RENDER_SCALE` (0.2 to 1) overrides it for one run.

**Grass and leaves** (on by default, off in the low preset) draws the ground
grass cards, the near-field virtual blades and the leaf tufts. Switching it off
is a large speed gain: the blades and tufts trace rays for every grass and leaf
pixel.

**Surfel size** (0.5 to 2) grows or shrinks the surfel disks of the *Surfels*,
*3DGS* and *Hybrid* renderers: small is crisper but can leave gaps, large is
softer. **Animal
fur** draws the coats of the animals; the low preset switches it off.

**Renderer:** *Surfels* is the default. *3DGS* fades voxels with few neighbours
into soft Gaussians and draws posts and rails as long splats along them; *Hybrid*
has the same soft rims but keeps posts and rails as solid voxel faces. Both are
slightly slower than *Surfels*, and changing to or from *3DGS* reloads the
world. *Voxels* raymarches the voxel world; it is about three times slower, and a lamp that should be dark can still
glow on one side there. The quality presets leave the renderer alone.

If fullscreen shows no picture for two seconds (seen now and then on a
hybrid-graphics laptop under X11), the game switches to a window and says so.
The fullscreen setting stays; `F11` tries again, and `--windowed` starts in a
window straight away.

The game pauses when the window loses focus. The editor (sidebar, brush, editor
hotkeys, AI panel) is not available while playing.

**Story:** you wash ashore in the morning and must light the lighthouse for a
ship that passes at dusk. This page does not give away how.

**Tools.** The pickaxe digs holes into the volcano and other rock (`hard`
surfaces); every third blow breaks a stone loose, for the well. Rock in
buildings and the lighthouse can not be dug. A tool is never used on an animal:
the player says that he does not do such things.

**Staying alive:** the water of your well lies too deep to reach by hand, so the
bottle needs a rope. Besides the coconuts, you can chop logs with the axe at the
chopping block, lay and light a fire with them (it takes a torch to light it; one
laying burns six minutes) and grill the corn that grows by the cottage. None of
this is required for the story, but it feeds you.

**Side mission: a pot of soup.** A recipe book lies on the cottage's kitchen table;
reading it opens the mission "A pot of soup" in the mission book. The vegetable bed
west of the cottage has carrots, a cabbage and herbs (they grow back after a while);
with two vegetables, a handful of herbs, a full bottle and a burning fire, `E` at the
fire cooks the soup and you eat it.

The day starts at 07:00 and one game minute passes every three seconds. After
about half an hour it reaches dusk (17:45) and holds there until the great lamp
is lit; then night falls. If you reach the lamp early, you can rest until dusk.

## Saves

| What | Where |
|---|---|
| progress, inventory, position, time of day, logs and how long the fire burns | `scenery/<name>/saves/slot<n>/save.json` |
| dug and painted voxels | `scenery/<name>/saves/slot<n>/edits.vxw` |
| display settings, and which slot is played | `scenery/<name>/saves/settings.json` |

There are three saved games. **Saved games** on the main menu lists them (the day's
time and how much you have found) and switches between them; an empty one starts a
new game. `--new-game` and **New game** set aside only the slot being played.

Set `VF_SAVE_DIR` to use another folder: slot 1 is that folder itself, slots 2 and 3
and the settings live inside it. The
game saves after every pickup, dig stroke and interaction, every few seconds,
on pause and on quit. A new game, a save from an earlier version of the game
and a save that cannot be read move the old files aside (`*.old-<time>`,
`*.unreadable-<time>`); nothing is deleted. Game mode does not read or write
the editor's `runtime_edits.vxw` or `world.json`.

## Making a game: `game.json`

`scenery/<name>/game.json` is JSON with `//` comments. Positions are world
metres (`+x` east, `+z` north, `y` up). Loading checks every reference and
stops with a message naming the broken entry.

| Key | Meaning |
|---|---|
| `title`, `intro` | the main menu's heading and the opening panel |
| `spawn` | `pos` (feet) and `yaw` in degrees (0 = east, 90 = north) |
| `clock` | `start` and `stop` (`"HH:MM"`), `secondsPerMinute`; the day holds at `stop`. `night` (optional): where a called night ends up. Without a clock the sun stays where the scenery puts it |
| `player` | optional overrides: `height`, `radius`, `eye`, `walkSpeed`, `runSpeed`, `jumpSpeed`, `gravity`, `stepHeight`, `waterLevel`, `maxDive` (how far under the surface the feet go), `swimLimit` (a swimmer stays this close to x = 0 and z = 0) |
| `needs` | `thirstMinutes` (18), `hungerMinutes` (25), `refillMinutes` (20): real minutes of play until a meter is empty, at first and after a drink or meal. Without the block there are no meters. An empty meter ends the game and sets the save aside. `thirstVoice`, `hungerVoice` are spoken with the warnings |
| `quarry` | `mats` (terrain materials), `strikes` (per stone), `need`: with the `pick` ability, blows on those materials give stones |
| `well` | `ground`, `sand` (materials), `radius` (inside the wall), `stone` (its material), `waterLevel`, `rings`: a hole dug on `ground` until water shows becomes the well; each ring costs an equal share of the quarry's `need`; `voice` is spoken when it is finished. `needs` (flags, e.g. `item:rope`), `missing`, `missingVoice`: what the finished well still asks for before the bottle can be filled, and what is said while it is missing |
| `chop` | `ability` (granted by an item, default `chop`), `strikes` (per log), `need` (most logs carried), `blocks[]` (`pos`, `radius`): with the ability, blows at a block give logs; the wood is only counted, nothing is cut out of the world |
| `fire` | `pos`, `radius` (how near counts as at the fire), `logs` (laid at once), `burnMinutes` (real minutes one laying burns), `needs` (flags to light it, e.g. `item:torch`), `missing` (text), `region`: the flames are a region of the scenery, painted lit while the fire burns and back when it is out, so they glow and give light like a lamp. Authored by `tools/isle_campfire.py` |
| `climbables[]` | `base` (foot), `height`, `radius`: trunks that can be climbed |
| `table`, `barrel` | `pos`, `radius`: the kitchen's table (eat and drink) and water barrel (keeps one bottleful) |
| `reach` | how far the player can use and dig (m) |
| `dig` | `diameter` (one spade stroke, m), `pickDiameter` (one blow of the pickaxe), `animalRefusal` (what is said when a tool is swung at an animal) |
| `surfaces[]` | per material id: `name` (counted when dug), `sound` (`sand`, `grass`, `wood`, `stone`), `diggable` (the spade takes it), `hard` (rock: only the pickaxe takes it) |
| `props[]` | `id`, `file` (a micro `.vxw` in the scenery), `pos` (centre of the base), `yaw`, `tilt` (about X), `scale`. Props exist only in the game, not in `world.json` |
| `machines[]` | `layer` (a micro layer of `world.json`), `runsWhen` (flag), `brokenFile`: until the flag holds, the broken file stands in its place, still |
| `items[]` | `id`, `prop`, `name`, `prompt`, `message`, `voice`, `grants` (`dig`, `compass`, `torch`, `pick`), `buried` (can only be taken once it is dug out), `meal` (opened with the pickaxe and eaten; back after `refillMinutes`), `icon` (the picture in the bag and on the tool bar: `spade`, `pickaxe`, `axe`, `torch`, `bottle`, `rope`, `coconut`, `corn`, `carrot`, `cabbage`, `herb`, `book`, `key`, `compass`, `bag`, `note`, `cassette`, `can`, `cog`; without it a tool takes the picture of its kind), `tool` (the ability it grants that makes it a tool: `dig`, `pick`, `chop`), `toolName` (what the bag calls it), `held` (a micro file of the model in the hand; its grip is at the bottom, its haft along `+y`, its edge towards `+z`; see `tools/isle_micro.py`), `ingredient` (a kind of the recipe, e.g. `vegetable`; picked, carried, used up by cooking; the plant bears again after `growMinutes`), `cook` (a meal that is grilled at a burning fire instead, F; needs `meal` and a `fire` block), `eat` (text shown when eaten), `effects` |
| `interactables[]` | `id`, `pos`, `radius`, `prompt`, `needs` (flags), `missing` (text), `missingVoice`, `dusk` (only at the clock's `stop`; earlier, the player is offered a rest), `effects` |
| `audio` | sounds, music, speech and placed sounds; see [Sound](#sound) |
| `regions[]` | `id`, `min`, `max`, `lit`, `unlit`: a new game paints `lit` voxels in the box to `unlit`; the `light` effect paints every `unlit` voxel in the box to `lit` |
| `marks[]` | painted onto the ground at a new game: `shape` (`cross`, `disk`), `center`, `half` (arm length or radius), `width` (cross arm), `mat` |
| `objectives[]` | `text`, `until` (flag), optional `marker` for the compass, optional `mission` (the mission it is a step of; `main` when absent) |
| `missions[]` | `id`, `title`, `text`, `unlock` (flag that opens it in the book; empty: from the start), `done` (flag that completes it; empty: when its last objective is done). Without `missions` the objectives are one list. The step shown first is the followed mission's; one step of another open mission is shown beside it. A new or finished mission says so |
| `recipe` | `name`, `needs` (ingredient kind to count), `water` (a full bottle too, emptied by it), `message`, `voice`: cooked and eaten with `E` at the burning fire when the ingredients are carried |

Flags: `item:<id>` is set by picking an item up, `done:<id>` by finishing an
interaction, `won` by the `win` effect. The survival rules set `done:wellsite`,
`done:well`, `done:drink`, `done:stones`, `done:picked`, `done:eat`, `done:wood`
(the first log) and `done:fire` (the first fire), and `fire:lit` while a fire
burns (an emitter may wait for it), `have:<kind>` while enough of an ingredient is carried
for the recipe, and `done:cooked` when it is cooked. Each effect is a one-key object:

| Effect | Value |
|---|---|
| `flag` | a flag to set |
| `light` | a region id |
| `sun` | `night`: with a clock, night falls within seconds; without one the sun jumps and the world rebuilds |
| `sound` | `pickup`, `radio`, `generator`, `horn`, `click`, `gull`, … (`audio.sounds`, else `src/audio/synth.cpp`) |
| `voice` | a line of `audio.voices` to speak |
| `stage` | `kiss`: a first-person camera move to the face of the layer-bound person the interaction names, held a moment, then back (3.4 s; input is still while it runs) |
| `message` | text to show |
| `win` | the text of the final panel |
| `drink`, `eat` | `""`: refill thirst or hunger |

With a day clock the sun shadows follow the sun (see
[rendering.md](rendering.md#moving-sun-shadows-sun_relightcomp)); they are baked
when the world loads and retested a slice per frame after that.

## Lights and moving things in a scenery

These are scenery features, visible in the editor too.

- Only emissive voxels with air next to them glow and cast light, whether they
  are world voxels or cells of a micro object. The `world.json` key
  `"lamps": { "reach", "body", "day", "open" }` scales a scenery's lamp lights,
  dims lamps in daylight and names the materials of the lanterns themselves.
  Walls stop lamp light, however thin; a lit window shines out of both faces.
- The `world.json` key `"wind": { "strength", "heading" }` sways the ground
  grass in gusts over a steady breeze (strength 0 to 2; heading in degrees,
  0 = east). Without it the air is still. A headless render shows the moment
  given by `--animtime`.
- A micro layer's `"scale"` grows it about its base centre.
- In the game an animal looks up from grazing and watches you when you come close,
  and makes off when you run at it. Sheep keep together as a flock: they graze
  near each other, get up and follow when one moves off, and all run when one
  bolts. Goats are curious: walk up quietly and one comes over to look at you,
  stopping a little short, then loses interest for a while. Running still
  frightens them.
- The legs bend at the knee (front) and hock (hind). A hoof on the ground stays
  where it was put until it lifts, whatever the body does, and the leg bends to
  reach it; the steps follow the distance walked (a sheep at its 0.18 m/s takes
  about one step every three seconds with each leg). Turning on the spot it
  takes short steps; grazing it mostly stands, shuffling on to fresh grass every
  few seconds. The head nods a little in the walk.
- Walking animals turn with weight: the turning speed is eased (a sheep manages about
  60 degrees a second, a crab twice that), the head leads the turn, the feet step while
  the body comes round, and the further round an animal still has to go the less it
  walks off, so it turns first and sets off after.
- A micro layer's `"behaviour"` moves it:
  `grazer speed radius stride [flock NAME] [curious]` (walks and grazes;
  animals sharing a flock name keep together, `curious` ones come over to a
  quiet player), `scuttle speed radius` (a
  small rigid walker), `spin ax ay az degreesPerSecond`, or
  `soar radius speed startDegrees` (circles in the air, flapping now and then;
  the model faces `+Z` with its wings along `X`).
- At most 256 micro objects can be visible, counting those of `world.json` and
  the game's props.

LighthouseIsle's own micro objects are written by `tools/isle_micro.py`
(animals, wind wheel, cog, and the rope, axe and corn) and `tools/isle_prop_colors.py` (prop colours); the fire pit by `tools/isle_campfire.py`; its
lighthouse and windmill by `tools/isle_nature.py`; the rucksack by
`tools/isle_backpack.py`; one building, its parts and its textures by
`tools/isle_genhouse.py`.

## Sound

Castaway plays recorded effects, quiet music and spoken lines: footsteps by
surface, digging, doors and machines, waves, sheep, goats and gulls calling from
where they stand, the creaking wind wheel, the keeper's cassette and the player's
remarks. Where each file comes from is listed in
`scenery/LighthouseIsle/audio/CREDITS.md`.

**Options > Sound:** music, effects and voice volume, the **music track** and
**3D audio (headphones)**. *Automatic* plays the title theme in the menus, the
exploring piece in play and the ending piece after the win; picking one of the
three keeps it playing everywhere. With 3D audio, sounds in the world are rendered binaurally with
measured head responses by the binauraliser of the
[Spatial Audio Framework](https://github.com/leomccormack/Spatial_Audio_Framework)
(the engine of the SPARTA binauraliser plug-in); switched off, they pan in
stereo, which suits loudspeakers. The build uses it when OpenBLAS and LAPACKE are
installed (`libopenblas-dev`, `liblapacke-dev`; CMake option
`VF_SPATIAL_AUDIO`), and pans in stereo otherwise.

`VF_AUDIO_VOLUME=0.5` scales the volume (0 to 1), `VF_NO_AUDIO=1` turns sound
off. Without an output device the game runs silently. Headless runs open no
device; `VF_AUDIO_RECORD=file` writes what they would have played as raw 32-bit
float stereo at 44.1 kHz.

### The `audio` block of `game.json`

| Key | Meaning |
|---|---|
| `sounds` | name to a list of files (variants, one picked each time). A name without files keeps the synthesised sound (`chop` and the looping `crackle` of the fire are synthesised only) |
| `music` | `title`, `explore`, `win`: pieces that cross-fade with the screen and the quest |
| `voices` | line id to file; used by the `voice` effect, an item's `voice` and an interaction's `missingVoice` |
| `intro` | the line read with the intro panel |
| `say` | what he says at a moment of play: event name to a line id or a list of them, taken in turn, with a cooldown (the events the code names: `chop`, `wood_enough`, `stone`, `stones_enough`, `eat_<item>`, `refuse`, `torch_on`, `fire_lit`, `fire_out`, `mission_open_<id>`, `mission_done_<id>`, `swim_first`, `dive_first`, `breath_low`, `surface`, `gasp`; the diving ones are said once, the others again after a while). The words are in `audio/lines.json`, the code only names the moment |
| `emitters[]` | a placed sound: `sound`, either `layer` (a micro layer; the sound follows it) or `pos`, `loop: true` or `every: [min, max]` seconds, `near` / `far` (full volume / silent, metres), `gain`, `when` (flag, e.g. `fire:lit`) |

Files are paths inside the scenery folder (WAV, FLAC or MP3). The effects and
music are rebuilt from their sources with `tools/make_sounds.py`; the spoken
lines (`audio/lines.json`) with `tools/make_voices.py` and CosyVoice (the player's reference clip is `JAX.wav`, its first 10.33 s with the transcript in `ref.txt`; seed 7, the shipped lines' own; compact re-rolls of a few short lines used other seeds).

The `dive` block (`airSeconds`, `recoverSeconds`) switches diving on.

## Sophia

She can be asked for things in the typed conversation (look at her once you
have had the first talk, "Talk freely"), and she speaks and acts on her own.

- A local model (llama-swap, `VF_LLM_URL` / `VF_LLM_MODEL` / `VF_LLM_KEY`)
  answers with one JSON object: a sentence and an action. Her voice comes from
  `tools/live_tts_server.py`.
- What she can do is data: `game.json` `sophia.actions` (id, hint for the
  model, request phrases used when the model is away, spot, clip, tool, what
  she brings back, `needs`).
- On her own: `sophia.initiative` sets how often (seconds), how near you must
  be and what may be on her mind. `VF_SOPHIA_TALK=0` turns it off. Each remark
  is a model call, which may make llama-swap load the model into graphics
  memory.
- Model VRAM is guarded at start-up: the game unloads llama-swap's embedding
  models (the persistent group other tools use for search) and a watchdog
  thread unloads them again within seconds if another client reloads them
  while you play. On exit, the models that were loaded at start are loaded
  again. `VF_EMBED_GUARD=0` keeps the start-up unload without the watchdog.
  The game's own chat model is not touched.
- She walks by searching the ground for a way (`src/game/walk_path.cpp`): A*
  on a 0.5 m grid, clearance checked voxel by voxel for her width, the result
  pulled into straight legs. To a place behind her she turns on the spot first.
- A new game opens with both sitting on the sand (`game.json` `opening`); the
  first talk starts by itself, and she gets up after you do.
- At the fire you both sit on the log (`fire.seatDir`, `fire.seatY`; the log is
  the layer `isle_firelog`). While you sit together she talks more often
  (`sophia.initiative.seated`).
- Her mouth: the lower-jaw weights are in her model (`_JAW`) and the jaw follows
  the loudness of the line being spoken.

Models and motions are built from `scenery/LighthouseIsle/micro/sophia.blend`
with Blender:

| Script | Writes |
|---|---|
| `tools/build_sophia_mouth.sh` | `micro/sophia.glb`: head and neck re-weighting (the scanned weights left the face on the chest), hands bound to their own bones (`tools/blender_hands.py`; the engine adds a hand bone per arm, so clips can lay a palm flat), jaw hinge, teeth, tongue, slit lips (run this instead of exporting by hand) |
| `tools/blender_sophia_anims.py` | `micro/sophia_{chop,gather,wave,bench}.anim`; the bench arms are solved so her palms rest on the log |
| `tools/blender_player_body.py` | `assets/models/player_body.glb`, the first-person body (hand bones, half-closed fingers, forearms drawn out so the hands reach into view) |

## Work and wood

`src/app/game/player_work.cpp` poses the first-person arms (two-bone reach,
`voxel/arm_reach`) and moves the parked models of what gets chopped. The
`chopping` block of `game.json` names them (`round`, `roundHalf`, `coconut`,
`coconutHalf`) and `blockTop`, the world height of the chopping block's top.

The cut wood is photo-textured glTF, built by `python3 tools/isle_logs.py`
(shapes: `tools/blender_logs.py`; sawn ends: ambientCG TreeEnd001-004, CC0):
rounds, the chopping block, the woodpile behind the cottage and the trunk by
the fire. A model carries one colour and one normal picture, so each is an
atlas. The trunk by the fire has `"behaviour": "decor"` in `world.json` (seen,
not felt): what you sit on is the thin voxel core inside it,
`isle_firelog.vxw`.

## Testing

```sh
ninja -C build check
```

This runs the unit tests (the game rules are in `tests/test_game_*.cpp`) and
`tests/game_check.py`, which plays `tests/game/smoke.script` headlessly with a
temporary save folder and checks that the scenery is left untouched. A script
(`VF_GAME_SCRIPT=file`) drives the game at a fixed 60 Hz; its commands are
listed in `src/app/game/game_script.cpp` (`order ACTION` asks Sophia, `flag
NAME` starts part-way into the story, `snaplater N` takes a picture mid-walk).
While any message is on screen she holds still in conversation, so judge her
behaviour from a run that takes no screenshots.

`tests/game/sophia_check.sh orders|chat|own|opening|fire` checks her errands,
a typed request, her own remarks, the start of a new game and the camp fire. These take minutes and are not part of `ninja
check`, whose playthrough sends her on no errand: run them after changing her.
`chat` and `own` need llama-swap and the voice server.

For captures: `VF_TEST_SOPHIA_SPEAK=1` (speaking loop), `VF_TEST_SOPHIA_JAW=0.3`
(mouth held open), `VF_TEST_SOPHIA_ORDER=<action>`, `VF_TEST_SOPHIA_MIND=1`
(her own initiative in a scripted run), `VF_FP_BODY=0` (no first-person body). The stair waypoints of the island
come from `lighthouse_info()` in `tools/isle_nature.py`. The playthrough finishes
the main quest by teleport; it does not walk the way between its places.

`VF_HUD_SHOT=<frame>:<file.ppm>` captures the view with the HUD and menus, also
in a headless `--smoke` run (the file has red and blue swapped).

## Code

| Path | Contents |
|---|---|
| `src/game/` | rules without GPU or window: data, player body, state, saves, settings, dig planning |
| `src/audio/` | mixer, decoding, 3D placing, synthesis and the miniaudio device |
| `src/app/game/` | the binding to the engine: update, interaction, HUD and menus, script |
| `src/app/world/lamps.cpp` | which point lights exist |
| `src/voxel/micro_behaviour.*`, `micro_rig.*` | walking, spinning and flying objects |

## Not there yet

Creature behaviour that reacts to more than your nearness (food, tools, sound),
falling objects, and levels
larger than the 102.4 m world.

Known rough edges: a prop's sun shadow goes
within seconds of picking it up, but the faint darkening baked under it stays
until the next world rebuild.
