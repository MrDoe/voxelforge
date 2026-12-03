---
name: image-compare
description: Compare two images or renders numerically and visually — pixel diffs with noise floors, compact-change detection, region masks, crops/zooms for vision, side-by-side sheets. Use when verifying a render fix, A/B-ing two builds, two screenshots or a game capture against a headless shot, finding WHERE two images differ, or checking for holes/artifacts with pixel evidence instead of a caption.
---

# Image compare

Captions lie about a 0.1 % artifact; numbers lie about "does it look right".
Use numbers first, a zoomed vision pass second.

## Instruments

| tool | use |
| --- | --- |
| `scripts/compare_images.py` (this skill, numpy + PIL only) | stats / diff / sbs / crop / mask / grid — the default |
| `describe_image` on a CROPPED, zoomed region | qualitative second opinion (shape, "what is this") |
| ImageMagick `compare` (`/usr/bin/compare`) | quick RMSE/PSNR/NCC one-liner |
| NVIDIA FLIP (`pip install flip-evaluator`) — not installed | perceptual error for rendered images (`flip -r ref.png -t test.png`) |
| pixelmatch / odiff — not installed | AA-aware diffs with ignore regions (npm) |

## Rules that make the numbers mean something (AGENTS.md)

- **Same camera, same binary, same resolution.** A different `--cam` "changes
  88 %" by construction. Compare the camera before believing the diff.
- **Measure the noise floor first**, with the same instrument: two runs of one
  binary. Headless `--shot` is deterministic for a fixed camera and `--animtime`;
  a game window is not (TAA/clock/animal motion).
- **Exclude the world-wide water plane and sky** from "hole" metrics: a hole is
  sky/water visible INSIDE a solid silhouette, not water legitimately seen past
  a silhouette into a valley.
- **Freeze animated objects** for A/B renders (`VF_TEST_BEHAVIOUR_FREEZE`), and
  pass a fixed `--animtime`.
- **Scratch renders:** `VF_NO_OVERLAY=1` plus `VF_OVERLAY_PATH=/tmp/opencode/...`;
  the default overlay is a shared mutable session file.
- **The save slot can shadow the bake:** `scenery/<name>/saves/slot1/edits.vxw`
  stores whole chunks (schema 3), so a game capture can differ by GEOMETRY, not
  rendering. Diff against a fresh save or strip the overlay before blaming shaders.
- Screenshots for a human go to `tests/screenshots/`; scratch crops under
  `build/` or `.opencode/tmp/` (`describe_image` rejects paths outside the workspace).

## Recipes

### Exactness gate — the fix must be pixel-identical
```bash
S=.opencode/skills/image-compare/scripts/compare_images.py
python3 $S stats a.png b.png --thresh 4
# expect: mean|d| 0.00, "no pixel moves more than 4 codes"
```

### A/B two variants — floor first, then signal
```bash
python3 $S stats run1.png run2.png --thresh 10        # noise floor (same binary)
python3 $S stats before.png after.png --thresh 10 --map
python3 $S diff before.png after.png /tmp/opencode/d.png --gain 8
```
`--map` localizes the change (top→bottom rows, left→right columns).
`--window 16` reports the largest compact change: a regression is a compact
blob; dithering/AA scatters single pixels over the whole frame.

### Game screenshot vs headless render
The game draws a HUD; crop to the world region, and resize one side:
```bash
python3 $S crop game.png /tmp/opencode/gc.png 0 240 2560 1600
python3 $S stats /tmp/opencode/gc.png shot.png --resize-b --map
```

### Is it a hole?
```bash
python3 $S mask shot.png --kind sky                    # whole-frame sky share
python3 $S mask shot.png --kind sky --region 400,600,1200,1000 --save /tmp/opencode/m.png
python3 $S grid shot.png --ascii 120                   # luma map + ascii
```
A hole test measures the mask INSIDE a region bounded by geometry, and always
pairs with the no-water control (`VF_SPLAT_NOWATER=1`) when the water plane is
in play.

### Vision second opinion
1. Crop and upscale the region: `python3 $S crop shot.png build/crop.png X0 Y0 X1 Y1 --scale 3`
2. Then `describe_image("build/crop.png", systemPrompt="ONE concrete question, name the failure you are hunting")`.
3. Treat every claim as a lead; confirm with pixels.

Provider: `.opencode/opencode-rag.json` → `imageDescription` (2026-12-03: local
`qwen3-vl-8b` at `http://127.0.0.1:8080/v1`, key `sk-llama-local`, an
OpenAI-compatible llama.cpp router). The plugin caches config at load — the
shared service must be restarted after a change. Direct fallback (no plugin):
POST `/v1/chat/completions` with an `image_url` data URL; Ollama's
`minicpm-v4.6` is broken locally (incompatible mmproj blob).

Caption discipline: full-frame captions are generic; a tight crop gets specific.
Two false conclusions in this repo came from images (a "hole" that was the water
plane through a 0.2 m grid; a "bug" that was GPU contention) — pixels decide.

## Pitfalls

- **PPM**: the app writes PPM; PIL reads it, but `describe_image` rejects it —
  convert to PNG first.
- **Different sizes**: `--resize-b` resamples B (LANCZOS); for a gate, render
  both sides at one size instead.
- **HUD/UI**: crop it out or it dominates the diff.
- **Thresholds**: pick the threshold you will report and keep it; "0.008 % at
  thresh 10" and "2.64 % at thresh 0" are the same pair (TAA jitter).
- **Alpha / colour management**: the script converts to RGB; don't diff JPEG
  re-encodes against PNG originals.
- **The turning gate already exists**: `--selftest` turns the camera 20° and
  fails if the first frame differs from the settled one by >0.1 % — use it
  before inventing a new turn test.

## Related

- `.opencode/skills/vision/SKILL.md` — describe_image usage and limits.
- AGENTS.md — measurement rules; `tests/screenshots/` gallery.
- `.opencode/wiki/concepts/splat-edge-fade-measurement.md` — noise-floor precedent.
