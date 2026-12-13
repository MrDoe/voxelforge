---
title: Embedding-model VRAM guard (game start unload, watchdog, restore on exit)
tags: [game, llama-swap, vram, gpu-contention, startup]
sourceRefs: [src/app/game/game_chat.cpp, src/ai/ollama_client.cpp, src/ai/ollama_client.hpp, docs/game.md]
lastReviewed: 2026-12-14
---

# Embedding-model VRAM guard

The game mode unloads llama-swap's **embedding models** at start and keeps
them unloaded while it runs; on exit it restores whichever were loaded at
start. It exists because the embedding group is `persistent: true` in
`llama-swap.yaml` (never TTL-unloaded), and resident-but-idle VRAM plus
early-run contention is enough to trip the game's auto-resolution downstep
for the whole session.

## Mechanism (`game_chat.cpp`, committed `1fdcc94`)

1. `App::initGame` calls `gameUnloadEmbeddingModels()` right after loading
   `settings.json` — before any world/GPU work. It reads `/v1/models`
   (id + `status.value` per model, parsed by `modelStatuses()`), records
   every `*embed*` id and which were `loaded`, then `POST /api/models/unload`
   per model. The `llmUrl` comes from the settings file because
   `g.settings` is not fully applied yet at that point.
2. A watchdog thread (`GameRuntime::embedGuardThread`) polls the model
   status every 3 s and unloads any embedding model found `loaded` again,
   logging the external reload. This is the *only* prevention available:
   llama-swap has no per-model disable/lock route, and the global
   `POST /api/models/pause` ("unload all, reject requests") would also
   reject the game's own Gemma chat.
3. `gameRestoreEmbeddingModels()` stops the guard and reloads the
   start-loaded set with a warm-up `POST /v1/embeddings`. It runs as the
   first line of `shutdownGame()` and again (idempotent) from `App::~App`
   for exits that skip the shutdown epilogue. A hard kill/crash skips the
   restore; the next embedding request loads the model as usual.
4. `VF_EMBED_GUARD=0` keeps the one-shot unload without the watchdog.
   Editor mode never touches the supervisor.

## The trap that made v1 a no-op

`OllamaClient::httpGet` sent **no `Authorization` header** (`httpPost`
did), so against llama-swap's `apiKeys` the models list returned 401,
`listModels()` came back empty, and the first unload loop silently did
nothing. `httpGet` now sends the bearer; `OllamaClient::getJson()` is the
public wrapper the guard polls through. Lesson: a best-effort startup
cleanup that cannot fail loudly is indistinguishable from not running —
log the list failure, not just per-model failures.

## Verified cycle (2026-12-14, headless `--smoke`)

Jina loaded at start → game start logs both unloads + `guard on (2 models);
1 restore on exit` → an external embeddings call reloads Jina mid-run →
guard re-unloads it within ~3 s (status `unloaded` mid-run) → smoke exit
logs `restored embedding model ... on exit`, Jina `loaded` again, and the
never-loaded qwen3 embedding stays `unloaded`. Full `ninja check` 3/3 PASS
on a quiet GPU (a Claude parallel render during the first run caused the
known resolution `1.00` flake at `smoke.script` line 199).

Related: [[concepts/sophia-arc-plan]] (the in-game chat this guard must
not starve), and the quirk store entry on the httpGet bearer gotcha.
