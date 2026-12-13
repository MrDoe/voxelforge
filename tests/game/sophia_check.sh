#!/bin/sh
# Sophia's behaviour, checked by hand: minutes long, so not part of `ninja check`.
#   tests/game/sophia_check.sh orders|chat|own|opening|fire [log]
# "orders" needs nothing else; "chat" and "own" need llama-swap (and the voice
# server for her voice). The game window must be able to draw.
set -eu
cd "$(dirname "$0")/../.."
what=${1:?orders, chat or own}
log=${2:-$(mktemp)}
save=$(mktemp -d)
case $what in
chat) export VF_TEST_CHAT="Could you get us some firewood, please?" ;;
own) export VF_TEST_SOPHIA_MIND=1 ;;
opening) export VF_TEST_OPENING=1 ;;
esac
status=0
VF_SAVE_DIR=$save VF_SCREENSHOT_DIR=$save VF_NO_AUDIO=1 \
    VF_GAME_SCRIPT="$PWD/tests/game/sophia_$what.script" \
    timeout 600 ./build/voxelforge --game --scenery LighthouseIsle --smoke 100000 \
    --width 480 --height 300 >"$log" 2>&1 || status=$?
grep -E 'game script: (PASS|FAIL)|sophia (order|finished|delivered|answers|says)' "$log" || true
echo "log: $log (exit $status)"
exit "$status"
