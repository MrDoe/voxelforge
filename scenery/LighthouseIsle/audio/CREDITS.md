# Where Castaway's audio comes from

`tools/make_sounds.py` builds `sfx/` and `music/` from the sources below;
`tools/make_voices.py` builds `voice/` from `lines.json`. All downloaded sounds
are released under CC0 (public domain).

## Sound effects

| Files | Source | By | Licence |
|---|---|---|---|
| `step_*`, `land_*`, `dig_*`, `cog_fit` | [Impact Sounds](https://kenney.nl/assets/impact-sounds) | Kenney | CC0 |
| `pickup_*`, `key`, `unlock`, `door`, `creak_*` | [RPG Audio](https://kenney.nl/assets/rpg-audio) | Kenney | CC0 |
| `barn_open`, `barn_shut` | slowed and mixed from `creak_1`, `land_1` and `click` | Kenney | CC0 |
| `click` | [Interface Sounds](https://kenney.nl/assets/interface-sounds) | Kenney | CC0 |
| `waves` | [Beach Ocean Waves](https://opengameart.org/content/beach-ocean-waves) | jasinski | CC0 |
| `gull_*` | [Solo Seagull Sound Effects](https://opengameart.org/content/solo-seagull-sound-effects) | OpenGameArt | CC0 |
| `sheep_*` | [Sheep Baa](https://opengameart.org/node/132779) | recorded by mikewest | CC0 |
| `goat_*` | [Goat #2](https://bigsoundbank.com/goat-2-s1381.html) | BigSoundBank (Joseph Sardin) | CC0 |

The generator, ship's horn, radio crackle, jump and water step are still
synthesised by the game (`src/audio/synth.cpp`).

## Music

Three instrumental pieces generated with [Suno](https://suno.com) (model v6) on
the project owner's paid account:

| File | Title | Clip |
|---|---|---|
| `music/title.mp3` | Castaway - Shore (menu theme) | `c41aa885-fac1-46fc-a6cc-1adabe6e2194` |
| `music/explore.mp3` | Castaway - Evening on the Island | `c6f04578-6266-4adc-bd61-b60320e7ecaa` |
| `music/win.mp3` | Castaway - The Light (ending) | `6a47787a-820c-4215-8cb6-4d3dee51796d` |

## Voices

Synthesised with [CosyVoice 3](https://github.com/FunAudioLLM/CosyVoice) from
short reference clips supplied by the project owner (player: "Jax"; the
keeper's cassette: "Mara"). The reference clips are not part of the repository.
Sophia, the other survivor (`sophia_hello` … `sophia_kiss_loop`), is cloned
from the "Clio" reference — deliberately not "Mara", so her living voice is
never confused with the keeper's cassette. The intro line was re-spoken with
"Jax" when she was added to the story. Her model is the Renderpeople free
animated person "Sophia" (idling take), re-posed and textured at 2048².
