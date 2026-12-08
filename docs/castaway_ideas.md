# Castaway: ideas for later

Brainstormed on 2026-12-08. **Nothing here is designed, approved or built.**
How the game works today: [game.md](game.md).

## The aim

The game today is a good chain of errands: find a thing, use it, find the next,
until the ship answers the lamp. These ideas add surprises, reasons to wander,
and things the island does on its own.

## The ideas

Sizes are rough guesses, not checked against the code: **S** mostly data and
small models, **M** some new game code, **L** new systems.

| Idea | What the player gets | Builds on | Size |
|---|---|---|---|
| **Messages in bottles** | Eight pages from keeper E., washed up or hidden around the isle, slowly telling what really happened on the night of the storm | the keeper's note and tape, pickups, voice lines | S |
| **A wreck beyond the reef** | Your own ship lies on the bottom. Dive for a locked chest and watch your air | diving, the reef, the air meter | M |
| **A goat that adopts you** | Feed it once and it follows you. Now and then it digs something up, or eats your cabbage | the goats, the vegetable bed | M to L |
| **Fishing** | Make a rod from a stick and twine, fish off the jetty, grill the catch | the jetty, the fire, grilling | M |
| **Beachcombing** | Each morning the tide leaves new things: driftwood, a boot, a rubber duck | pickups, things that grow back | S to M |
| **The storm returns** | Wind rises on the way to the lighthouse, rain puts out the fire, lightning shows the way | the fire, the day clock | L |
| **A night climb** | The stair lanterns fail and you go up by torchlight | the stair lanterns, the torch | S |
| **Stay or leave** | The ship arrives. Row out and go home, or stay as the new keeper with an open island | the ending, the old rowboat | M to L |
| **Build a shelter** | Put it up one wall at a time from chopped logs, then sleep in it to reach morning | the axe, the fire, the day clock | L |

## Suggested order

This is Claude's suggestion; no order has been chosen.

1. **The wreck and the bottle pages together.** They use the diving, reef and
   voice that already exist, and give the island a mystery. The chest can hold
   the last page.
2. **The goat.** The one people would tell friends about.
3. **The storm.** The most spectacular and by far the most work.

## Related: chopping logs

Asked for on 2026-12-08 ("when chopping wood we need to take a log and cut
it"), not built yet. Today the axe is swung at an empty block and a log is only
a number.

Proposal, waiting for a yes: a log pile beside the block; **Use** takes one log,
**Use** at the block stands it up, three axe blows split it into two halves that
you see fall. The other sources of logs considered were driftwood on the beach
and felling trees (much bigger).

## Limits to keep in mind

- The scenery has room for 256 small objects; 166 were in use on 2026-12-08.
- The world cannot simply be made larger, so new places have to fit inside it,
  and the wreck inside the diver's limits (`player` in `game.json`).
- The Android version has to run whatever is added.
