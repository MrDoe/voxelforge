# Castaway: thirst, hunger and the well (design)

## Intent
The story starts earlier. The day is spent staying alive; lighting the
lighthouse stays the finale and happens at dusk.

## Decided by the player-owner
- The player gets thirsty and hungry. Ignoring it long enough ends the game.
- After game over the story restarts at day one, on the beach.
- Well: dig a hole on grass (not the beach), find a pickaxe, carve stones from
  the volcano, build a stone wall into the hole, find a bottle, fill it with
  fresh water, drink.
- Food: climb a palm, get a coconut, open it with the pickaxe.
- A kitchen is added to the cottage.
- Free digging, guided building (approach C).
- A deep enough hole shows water.
- Shadows move with the sun over the day, without reloads, at low cost.

## Approaches considered
- **A, guided:** fixed well spot, one key press per step. Cheapest; feels like
  fetching.
- **B, free building:** place every stone by hand. Most satisfying, but the game
  must judge whether any shape is a well. Large, easy to get stuck.
- **C, chosen:** dig anywhere on grass, then the wall rises ring by ring.

## Not wanted
Cooking, crafting, building anywhere else, judging free-form walls.

## Proposals (not yet confirmed; change any of them)

**Order.** Backpack and spade; well and drink; coconut; then today's story
(barn, note, key, cog, power, cassette, petrol); great lamp.

**Clock.** Start 07:00, about 3 real seconds per game minute, hold at 17:45
(dusk) until the lamp is lit, so a slow player never misses the ship. The lamp
can only be lit at dusk; arriving early offers "rest until dusk". Objective
texts that assume evening ("It will be dark soon") are rewritten.

**Meters.** Thirst and hunger on screen. Thirst empties 18 minutes after the
start, hunger 25. A drink or a coconut refills one; it then lasts 20 minutes.
Warnings (message and voice) at one third and one tenth; below one tenth no
running and no climbing, and the view dims. Paused with the game. Resting until
dusk does not drain them.

**Game over.** A panel says why. "Try again" moves the save aside (as a new game
does) and starts day one, so Continue can never reload a starving player.

**Well.**
- Grass only. Digging sand never makes a well site; a hint says the water there
  would be salty.
- The player digs until water shows (sea level, -0.9 m); about 1 m across. One
  well. It must be impossible to get trapped: the player can always climb out.
- The well uses the existing water at its fixed level; no new water system.
- The pickaxe lies at the foot of the volcano. Three strikes on volcanic rock
  give one stone; 12 stones build the wall in four rings, one press each.
- Water stays visible inside the wall. The bottle is found in the cottage kitchen.
  `E` at the well fills it; the bottle can be drunk from anywhere.

**Coconut.** One or two coconut palms near the beach (the island's palms are date
palms). At the trunk, hold forward to climb, back to descend; `E` picks a
coconut. Set it down and strike with the pickaxe to open and eat. Falling does
no harm.

**Kitchen.** Used a little: eat and drink at the table, a water barrel that can
be topped up at the well. Stove, worktop, shelves, pots and jugs as scenery, in
a few combined objects. Bed, cassette, lamp and doorway stay.

## Constraints and what is new
- Exists: pick-ups, interactions with flags, objectives, spade digging, saves.
- New: meters and game over; a pickaxe action; counted stones; adding voxels in
  game mode; climbing (the player
  can walk, jump and swim); a "dusk" condition on an interaction; resting.
- Volcanic rock (material 35) is not diggable today.
- The island is close to its limit of small detailed objects.
- Existing saves become outdated.
- Tests: extend `tests/game/smoke.script`; no extra game launches.
- The phone version needs the same controls.

## Moving sun shadows
Today each surfel carries a shadow baked on the CPU when the world loads.

- **Chosen (proposal): refresh on the GPU, a little each frame.** A compute pass
  re-tests sun visibility for a few chunks per frame, nearest first, and blends
  old to new. Cost is spread out and nothing reloads.
- Test every pixel every frame: simplest, but a constant cost, bad on the phone.
- Bake several sun angles and blend: no cost per frame, but more memory and load
  time, and every dig must redo all of them.

Leaf cards, grass and small detailed objects have their own shading and must be
checked too. Frame cost is measured before and after, on PC and phone.

## To find out first
- Whether the GPU already holds enough of the world for the shadow pass.
- Whether added voxels survive save and load in the game's edit file.
- Inland ground heights, so the digging to water is not tedious.

## Left to the builder
Models, sounds, voice lines, exact positions, screen layout of the meters, and
how the above is split into steps.
