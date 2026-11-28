#!/usr/bin/env bash
# Play Castaway, the game on scenery/LighthouseIsle (docs/game.md).
#   ./play.sh              continue (or start) the game
#   ./play.sh --new-game   set the current save aside and start over
# Extra arguments are passed to voxelforge. VF_SCENERY_GAME picks another
# scenery with a game.json.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${BUILD_DIR:-build}"

if [[ ! -f "$ROOT/$BUILD_DIR/build.ninja" ]]; then
  cmake -S "$ROOT" -B "$ROOT/$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release
fi
ninja -C "$ROOT/$BUILD_DIR" voxelforge vf_shaders

exec "$ROOT/$BUILD_DIR/voxelforge" --game \
  --scenery "${VF_SCENERY_GAME:-LighthouseIsle}" "$@"
