# Sceneries

A **scenery** is one complete world in its own folder under
`scenery/<name>/`. It holds the terrain, every object layer, the AI's
additions and your brush edits. Two ship with the repo:

- **LakesideHamlet**: a village by a lake. It is the default.
- **LighthouseIsle**: a tropical island with a lighthouse, jungle and walk-in
  buildings (see [LighthouseIsle](lighthouse_isle.md)).

To make a new world, copy a scenery folder, or write a fresh `world.json`
plus layers, and switch to it.

## What's in the folder

```
scenery/
  last.json               which scenery was used last (not in git)
  LakesideHamlet/
    world.json            the manifest: layer list, textures, saved UI settings, sun
    heightmap.png         terrain height map
    landscape.vxw         terrain surface voxels
    hamlet_*.vxw          object and scatter layers
    ai_edits.vxw          the layer that AI primitives and Import copies go into
    micro/                micro objects, with their .rig / .skin / .anim side files
    game.json             only in a playable scenery: the game ([Game mode](game.md))
    audio/                that game's sound effects, music and speech
    runtime_edits.vxw     your brush edits (the overlay; not in git)
    mcp_intents.jsonl     live-edit requests from vf_mcp to the app (not in git)
    mcp_results.jsonl     the app's answers to those requests (not in git)
```

`assets/` is not part of any scenery. It is a **shared library** that every
scenery uses: `assets/textures/` holds the material photos (bound by each
manifest's `textures` table) and `assets/models/` holds STL/OBJ files for
import. A scenery can also override a texture locally.

## Which scenery opens

`vf::voxel::scenery::root()` takes the first of these that applies:

1. `--scenery NAME` on the command line (this run only; `last.json` isn't
   changed)
2. the `VF_SCENERY` environment variable (a folder name or an absolute path)
3. `scenery/last.json`, written whenever you switch, so **the last world you
   used opens next time**
4. `LakesideHamlet`
5. the first `scenery/*/world.json` found

Tests always set `VF_SCENERY=LakesideHamlet`, so your own last choice can't
change test results.

A scenery that can be played also holds `game.json`; its saves go to
`saves/` inside the folder, which git ignores ([Game mode](game.md)).

## Switching

In the app, open **World** (`Ctrl+2`), pick a folder in the **Scenery**
group and press **Switch**. The world reloads in place and `last.json` is
updated. Brush edits are saved to the world you're leaving before anything
moves, so edits never leak between worlds. If the new world fails to load
(missing height map, broken manifest), the app goes back to the previous one.

From scripts, use `--scenery NAME` for one run or set `VF_SCENERY` for any
process. Agents can call `set_scenery` or set `"scenery"` through `set_ui`.

## What moves with a switch

Every world path is resolved through `root()`, so a switch changes all of
these at once: the manifest, the terrain, the object layers, the micro
objects, `ai_edits.vxw` and the overlay. A headless run in one scenery
therefore can't overwrite another scenery's edits. Textures come from the
shared library, so they keep working after a switch.

> **Careful with headless runs.** A run that edits the world rewrites the
> active scenery's `runtime_edits.vxw`. Set `VF_OVERLAY_PATH=/tmp/…` for
> scratch runs. The app also rewrites `world.json` from its layer list, so
> check `git diff scenery/` after a test that toggles layers.
