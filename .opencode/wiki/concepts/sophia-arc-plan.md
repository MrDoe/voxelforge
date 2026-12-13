---
title: Sophia arc — presence, agency, face (plan)
tags: [sophia, game, dialogue, cosyvoice, animation, decision-model, plan]
sourceRefs: [scenery/LighthouseIsle/game.json, scenery/LighthouseIsle/audio/lines.json, tools/make_voices.py, src/app/game/game_mode.cpp, src/app/world/micro_objects.cpp, src/voxel/micro_mesh.cpp, shaders/glb_mesh.vert, src/voxel/micro_behaviour.hpp, src/voxel/micro_behaviour.cpp, scenery/LighthouseIsle/micro/sophia_stand.anim, tests/game/sophia_stand.script]
lastReviewed: 2026-12-12
---

The full Sophia feature arc as designed 2026-12-11, across four tracks.
User-directed sequence: talk + CosyVoice opening → agency dialogues → tools/work →
love + shared bed → decision-model steering → face/hair animation. The kiss
interactables are **enabled** and gated by `love:inlove` (Track A4 landed;
`enabled:false` was only the interim state).

## Status snapshot

| Item | State |
|---|---|
| Opening rewrite (wake beside her, stand, ask "are you okay?", boat/shipwreck beats) | done — game.json intro + `sophia_talk`, spawn yaw 100→189 (faces her) |
| CosyVoice speech (intro/player/sophia plan/water/keeper/lamp/ambient/fire/soup/work/evening) | done — regenerated 2026-12-12 with `--backend cpu` (the 2026-12-11 batch was CUDA-backend noise, issue #15; see quirk `f4bd8a61`). Player speed 2.0, sophia 1.4, per-line seed re-rolls; **all 25 lines verified by large-v3 transcription** (ratio ≥0.83; most 1.00). Onset trim needs a 0.35 s margin before the first loud syllable — 0.08 clipped quiet first words ("The keeper…", "With a list…"). Refs Jax (player) / Clio (sophia), `~/tts_test/output/breeze_voices/`; broken batch backup `/tmp/opencode/voice-broken-backup/` |
| Agency dialogues (plan/water/keeper/lamp/ambient) + say-reactions (fire/soup) | done (data) — `sophia.work`-style needs-gating, in-character `missing` deflections |
| Kiss interactables | enabled, gated by `love:inlove` (A4 landed — the interim `enabled:false` state is gone; `InteractDef.enabled` mechanism retained) |
| Rotation-apply crash (vkQueueSubmit failed, GLB) | fixed — micro commit reload deferred to `pollWorldAndTextures` (`m_pendingMicroReload`) |
| Load opts: SDF BFS band-limit, parallel `bakeMeshSun`, BVH `bakeOcclusion` | done 2026-12-11 — load **43.3 s → 16.6 s** (Sophia GLB branch was 30.8 s: bakeOcclusion 26.8 s → 0.98 s); `test_micro` green (AO/SDF bit-identical) |
| Game gate over all of the above | **passed** (85–105 s runs, deterministic; steering/work/love ticks skip when scripted) |
| Work cycle (tools she found: axe/bottle/gather/fire) | done — `sophia.work` table, off-camera ticks, pending-gift delivery with voice lines |
| Love thresholds + shared bed + evening dialogue | done — affinity latch flags, barn-loft bed intercept, kiss entries re-enabled gated by `love:inlove` |
| Clef steering (topic choice) | done — async `/v1/systemone` client, cached by state hash, fallback order; verified live (`sophia steering -> sophia_plan` at spawn). Force-test hook `VF_SOPHIA_AI_FORCE=1` |
| Face: jaw speech + gaze/blink | implemented — rest-space shader deformation via face SSBO (binding 15) + `sophiaFace` envelope/gaze; numeric mouth-cluster verified (75 px, mouth bbox); **Claude visual verdicts still queued** |
| Hair wind | implemented — head-shell gust bend in `glb_mesh.vert`, scenery wind tuning; gust-pair numeric movement present, Claude verdict pending |
| Stand up + wander (opening sit → walk the beach) | done 2026-12-12 — `stage: "stand"` on `sophia_talk` writes `stood:<file>`; once voices/messages are quiet the one-shot `sophia_stand.anim` plays and hands over to the grazer gait; while dialogue plays she holds still and facets the player (`MicroBehaviour::converse`). Evidence: `tests/game/sophia_stand.script` (sitting → standing → 1.82 m world displacement) |

## Track A — presence, agency, survival

### A1. Work cycle: she uses her own tools (axe, bottle+rope, gathering)

Data table `sophia.work[]` in game.json; a tick in `updateGame` (skipped when
scripted/headless) fires when the player is >20 m away — she works off-camera,
so no seated-figure-sliding is ever seen; results are announced on return by
message + voice line. Outcomes only through existing state APIs:

- chop → `state.wood++` (her own axe, fiction established in `sophia_plan`)
- fetch water → player's bottle filled / `drink()` on proximity delivery
- gather → item granted (same bookkeeping as pickup: `inventory.push_back` +
  ability grants — mirror `gameUse` collect path exactly)
- tend fire → logs laid from her stockpile via the fire API (`layLogs` path)

Eligibility per job = `needs` flags (e.g. water job needs `done:sophia_plan`).
When several jobs are eligible, Track C picks; fallback = table order.

### A2. Affinity (love), deterministic

`sophia.affinity` table: milestone flag → points (`done:sophia_talk` 1,
`done:sophia_plan` 1, `done:cooked` 2, `done:windmill` 2, `done:radio` 1,
lamp lit 3…). Thresholds latch persistent flags `love:warm` / `love:close` /
`love:inlove` (recomputed when flags change; flags already persist in saves).
Thresholds stay deterministic on purpose — quest logic must remain
gate-testable; the decision model only *flavors* behaviour around them.

### A3. Shared bed

Existing rails: `GameScreen::Rest` + `state.restUntilDusk(clock)` (today
reached via dusk-gated `TooEarly` interactables), barn bedroom with
`isle_barn_bed` micro layer (key is up there too).

- New `bed` interactable at the bed (pos from the `isle_barn_bed` layer).
- Below `love:close`: plain Rest flow (diegetic sleep spot).
- At `love:close`+: engine branch in the `Done` path — teleport her layer to
  the bed (behaviour offset/homeOffset; the time-skip hides the pop), rest to
  dusk, latch `sophia_morning_ready`; `sophia_morning` interactable (layer
  aim already follows her object) plays the morning-after lines once.

### A4. Kiss returns through the love gate

Flip the three kiss entries to `"enabled": true` and add `"love:inlove"` to
their `needs` (missing text already in-character). Until A2 lands they stay
disabled — verified by the user 2026-12-11.

## Track B — face & hair animation

### B0. GLB audit (2026-12-11, `scenery/LighthouseIsle/micro/sophia.glb`)

Single mesh (105,731 verts, one material/texture), **no morph targets**, no
embedded animations (sit is the external `sophia_sit.anim`). Skeleton joints
include `jaw`, `eye_l`, `eye_r`, `brow_l`, `brow_r`, `head`, `neck`.
Rest space: +X is facing (eye/jaw offsets sit at +X from head). So mouth and
eyes are **bone-augmentation** problems on the CPU pose path
(`MicroBehaviour::animateBones` → boneRot/boneXform → pass upload), not
blendshape work. Hair has no separate mesh/material — mask by geometry.

### B1. Mouth that speaks (jaw)

After `animateBones`, compose a small rotation into the jaw bone (found by
joint name in the rig) about its local X axis, angle ∝ speech envelope
(0 → ~10°). Envelope source, in preference order: (1) mixer voice level if
exposed (`src/audio/mixer.hpp` — `speaking()` gives the current line id;
check for an RMS/level getter), else (2) synthetic syllable envelope from
the line text (vowel density × elapsed time). Gate: only while a Sophia
line is sounding (`mixer.speaking()` names her line ids), only for her world
(resolved by layer name from game.json `sophia` block → micro index).

### B2. Movable eyes (+ blink, brows)

Same augmentation point: eye bones get gaze rotations toward a look target
(player camera world pos; clamp yaw ±18°, pitch ±12°), with saccades (new
jittered target every 1.5–3.5 s, seeded RNG) and blinks (eye-bone Y scale
0.12 for ~110 ms every 2.8–5.5 s). Brow raise (small rotation) while she
speaks a question — lines are authored, so this can key off line id sets in
data later; v1 = subtle constant brow activity tied to speaking.

### B3. Hair in the wind

Vertex-stage bend in `glb_mesh.vert`, weighted by a head-shell mask in rest
space: uniform head centre (rig head bone rest position, passed once at
upload) + radius; weight falls off outside the shell and grows below/behind
the crown. Wind = the scenery `wind` tuning the fur/grass passes already
read (`loadWindTuning`) + gust noise by world position/time. Per-world
enable uniform (zero = off) set only for Sophia's GLB world. Amplitude
≤ ~2.5 cm at tips so mask false-positives (ears, shoulders in the shell)
stay invisible. Fallback if the shell mask misbehaves: offline-baked mask
attribute (loader lane) — only if screenshots demand it.

### B4. Verification (numeric, no vision model)

Headless game shots at spawn (she is ~2.5 m from the camera, face in frame),
speaking vs silent pairs; numeric masks over the mouth/eye/hair regions
(PIL; shots land in `tests/screenshots/`). Do **not** use `describe_image`
for this — it routes to qwen4 via llama-swap and reloads the 14.4 GB model
we just banished for framerate. Jaw sign/axis errors and eye-gaze direction
are exactly what the mouth/eye-region pixel deltas catch.

## Track C — decision-model steering (Clef)

Backend: Clef-Flash via llama-swap `POST http://127.0.0.1:8080/v1/systemone`
(Bearer `sk-llama-local`); warm 0.1–0.7 s; first call may swap-load the model
(ttl 600 s; CPU-lean cmd — no `-ngl 99`, so no VRAM fight with the game).

- **Selects, never writes**: authored lines only. A `choice` question picks
  which available Sophia topic to offer (criteria text in game.json
  `sophia.topics[]`); the same client later picks her work priority (A1).
- Async single-flight worker, 2.5 s timeout, result cached until flags/
  inventory change; any failure → deterministic fallback order.
- Off when scripted/headless or `VF_SOPHIA_AI=0` (gate stays green).
- Affinity thresholds (A2) stay deterministic; the model may flavor topic
  order around them, never gate quest logic.

## Track D — performance (in flight)

Load 46 s → **16.6 s measured** (2026-12-11): F1 band-limited
`buildMicroSdf` BFS (cap `kMicroSdfMaxSteps=16`, bit-identical clamp), F2
parallel `bakeMeshSun` corner marches (same values), and the big one — a
BVH over the triangle soup in `bakeOcclusion` (nearest-pruned traversal,
exact same minima/AO; Sophia's branch was 30.8 s of the old wall, mostly
24-ray × bucket-union tests per vertex). `test_micro` green throughout.
Remaining: layered/SVO ~4.9 s, micro ~4.2 s, surfelize ~6.1 s.
Render baseline after qwen4 unload: geo 19.2 ms @1600×900 LighthouseIsle
spawn (~49 fps headless, max quality); further bisect (fur/grass) only if
the fps budget demands it. See [[concepts/load-time-field-build]].

## Verification matrix

| Stage | Gate |
|---|---|
| Data/dialogue/voice changes | `ninja -C build check-game` (VF_NO_AUDIO inside) |
| SDF/bake changes | `test_micro` (SDF sign/quantisation pins) + load-time A/B |
| Face/hair animation | numeric screenshot masks (B4) + in-play smoke |
| Steering | game gate with `VF_SOPHIA_AI=0` (deterministic), manual interactive check |

## Open questions

- Her `grazer` behaviour vs the sit clip: **resolved 2026-12-12** — the sit
  clip no longer pins her forever. A conversation hold keeps her still and
  facing the player while dialogue plays; after it, the one-shot stand clip
  ends and the grazer gait owns her (see [[animal-gait]]). Work visuals now
  depend on the wander only.
- Mixer RMS exposure for B1 envelope vs synthetic syllable envelope.
- Was there a scripted kiss proof (wiki log 2026-12-10) that the
  `enabled:false` flip now breaks? The main quest script does not reference
  kiss; confirm no gate does before A4 re-enables it gated by love.

Related: [[concepts/lighthouse-isle]], [[concepts/glb-texture-biped]],
[[concepts/animal-gait]] (behaviour/clip ownership), [[concepts/load-time-field-build]].
