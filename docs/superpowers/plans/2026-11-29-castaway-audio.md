# Castaway audio and speech Implementation Plan

> **For agentic workers:** executed inline in the worktree `voxelforge-audio`,
> branch `feature/castaway-audio`. Steps use checkbox (`- [ ]`) syntax.

**Goal:** sound effects, animal and ambient sounds placed in 3D, quiet music and
spoken lines in Castaway.

**Architecture:** a pure software mixer in `vf_game` (testable without a sound
card) renders everything; `AudioEngine` only feeds the output device. A
`Spatializer` places positional voices: the Spatial Audio Framework's
binauraliser (the engine of the SPARTA binauraliser plug-in) when it can be
built, a stereo pan otherwise. Which file plays for what is data in
`game.json`.

**Tech stack:** miniaudio (decode + device), Spatial_Audio_Framework v1.3.4
(ISC core, OpenBLAS + LAPACKE), CosyVoice 3, Suno, CC0 recordings.

## Global constraints

- Only CC0 downloads; every source listed in `scenery/LighthouseIsle/audio/CREDITS.md`.
- No GPL code: SAF's optional GPL modules stay off; SPARTA plug-in code is not used.
- No sound device is opened by tests (`VF_NO_AUDIO=1`); nothing is played aloud.
- Scenery data decides files and places; no scenery paths or ids in C++.
- Missing audio never stops the game: synthesised sounds remain the fallback.

## Tasks

- [x] Assets: effects (`tools/make_sounds.py`), music, voices (`tools/make_voices.py`)
- [x] Mixer, decoding and pan spatialiser with unit tests
- [x] SAF spatialiser and build option `VF_SPATIAL_AUDIO`, with a direction test
- [x] `game.json` `audio` block: parsing, checks, tests
- [x] Game wiring: footsteps, interactions, animal and ambient emitters, music, speech
- [x] Options "Sound": music, effects and voice volume, 3D audio switch
- [x] Script expectations, `test-game`, docs
