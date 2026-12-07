# Testing

The suite is small and fast on purpose. Run all of it:

```sh
ninja -C build check        # builds, then runs the 3 tests (about 2 min)
```

| Test | What it covers |
|---|---|
| `unit` | `vf_tests` (doctest): game rules, saves and settings, sound mixer, camera and collision, mesh levels of detail, a shader rule, and a few core cases each for world files, the chunk store, surfels and micro objects |
| `game` | one scripted playthrough (`tests/game/smoke.script`): new game, first find, survival and tools, diving, the main quest to the win (by teleport), the options (resolution, time of day, renderers, music, grass). It fails when a render pass drops objects over its limit |
| `gpu_selftest` | the renderer's built-in `--selftest`, on Lakeside Hamlet |

- One unit case or a group of them: `./build/vf_tests --test-case="chunk*"`.
- Tests that load a world need the baked terrain: after a fresh checkout run
  `ninja -C build world` once.
- Headless runs share the display and GPU. Use `VF_OVERLAY_PATH=/tmp/…` for
  every scratch render, and `VF_NO_AUDIO=1`.

Not covered any more: the walking between the quest's places, the MCP
server, the editor panels, and pixel checks of the renderers and effects. Until
2026-12-03 there were tests for all of these; git history has them. Older notes
in `docs/` and `AGENTS.md` that name `visual_check`, `live_edit_check`,
`micro_check` and the like refer to those removed files.
