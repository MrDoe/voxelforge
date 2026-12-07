#!/usr/bin/env python3
"""One scripted playthrough of the game; see tests/game/smoke.script.

usage: game_check.py <voxelforge binary>
"""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCENERY = ROOT / "scenery" / "LighthouseIsle"


def snapshot():
    """Hashes of the authored scenery. Saves and derived rig caches are not."""
    return {p: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in SCENERY.rglob("*")
            if p.is_file() and "saves" not in p.parts and p.suffix != ".rig"}


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    before = snapshot()
    failures = []
    with tempfile.TemporaryDirectory(prefix="vf_game_check_") as save:
        env = dict(os.environ, VF_SAVE_DIR=save, VF_NO_AUDIO="1",
                   VF_GAME_SCRIPT=str(ROOT / "tests" / "game" / "smoke.script"))
        for name in ("VF_OVERLAY_PATH", "VF_NO_OVERLAY", "VF_RENDER_SCALE"):
            env.pop(name, None)
        run = subprocess.run(
            [str(Path(sys.argv[1]).resolve()), "--game", "--scenery", "LighthouseIsle",
             "--smoke", "100000", "--width", "640", "--height", "400"],
            cwd=ROOT, env=env, capture_output=True, text=True, timeout=300)
        log = run.stdout + run.stderr
        # a pass over its object limit drops the rest and goes on: quest items vanish
        failures += ["objects were dropped: " + line.split("] ", 2)[-1]
                     for line in log.splitlines() if "the extra are dropped" in line]
        if run.returncode != 0 or "game script: PASS" not in log:
            failures.append("the playthrough failed:\n" + "\n".join(log.splitlines()[-25:]))
        else:
            saved = Path(save)
            if "item:backpack" not in (saved / "save.json").read_text():
                failures.append("the save does not hold the backpack")
            settings = json.loads((saved / "settings.json").read_text())
            if abs(settings.get("resolutionScale", 0) - 0.5) > 0.001:
                failures.append("the resolution choice was not saved")
    if snapshot() != before:
        failures.append("the run changed files in the scenery folder")
    for f in failures:
        print("FAIL " + f)
    print("game check: " + ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
