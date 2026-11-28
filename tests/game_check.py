#!/usr/bin/env python3
"""Headless gate for game mode: tests/game_check.py build/voxelforge

Plays tests/game/*.script against scenery/LighthouseIsle with throw-away save
folders and checks that
  - the quest can be finished on foot, and the finished state loads again,
  - progress survives a restart and "New game" restores the island,
  - the menus work and the rendering options are remembered,
  - a damaged save is set aside (not overwritten) and a new game starts,
  - a scenery without game.json fails with a clear message,
  - the scenery folder (manifest, layers, editor overlay) is left untouched.
"""
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCENERY = ROOT / "scenery" / "LighthouseIsle"
SCRIPTS = ROOT / "tests" / "game"
FAILURES = []


def check(ok, what, log=""):
    print(("PASS " if ok else "FAIL ") + what, flush=True)
    if not ok:
        FAILURES.append(what)
        for line in log.splitlines()[-25:]:
            print("    " + line)


def snapshot():
    """Hashes of the authored scenery. Saves and derived rig caches are not."""
    out = {}
    for p in sorted(SCENERY.rglob("*")):
        rel = p.relative_to(SCENERY).as_posix()
        if p.is_file() and not rel.startswith("saves/") and p.suffix != ".rig":
            out[rel] = hashlib.sha256(p.read_bytes()).hexdigest()
    return out


def play(binary, save, script=None, extra=(), scenery="LighthouseIsle"):
    env = dict(os.environ, VF_SAVE_DIR=str(save), VF_NO_AUDIO="1")
    env.pop("VF_GAME_SCRIPT", None)
    env.pop("VF_OVERLAY_PATH", None)
    env.pop("VF_NO_OVERLAY", None)
    if script:
        env["VF_GAME_SCRIPT"] = str(SCRIPTS / script)
    p = subprocess.run(
        [binary, "--game", "--scenery", scenery, "--smoke", "100000",
         "--width", "640", "--height", "400", *extra],
        cwd=ROOT, env=env, capture_output=True, text=True, timeout=600)
    return p.returncode, p.stdout + p.stderr


def passed(result):
    code, log = result
    return code == 0 and "game script: PASS" in log, log


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    binary = str(Path(sys.argv[1]).resolve())
    before = snapshot()
    with tempfile.TemporaryDirectory(prefix="vf_game_check_") as tmp:
        tmp = Path(tmp)

        check(*_named(passed(play(binary, tmp / "quest", "castaway.script")),
                      "the whole quest plays through on foot"))
        check(*_named(passed(play(binary, tmp / "quest", "after.script")),
                      "the finished game loads again: night, lamp lit"))
        (tmp / "quest" / "edits.vxw").unlink()
        check(*_named(passed(play(binary, tmp / "quest", "after.script")),
                      "a lost terrain file is rebuilt: the lamp is lit again"))

        check(*_named(passed(play(binary, tmp / "resume", "part1.script")),
                      "refusals hold and progress is made"))
        check(*_named(passed(play(binary, tmp / "resume", "part2.script")),
                      "progress survives a restart; New game restores the island"))
        old = list((tmp / "resume").glob("save.json.old-*"))
        check(len(old) == 1, "New game keeps the previous save")

        check(*_named(passed(play(binary, tmp / "menus", "menus.script")),
                      "main menu and rendering options work"))
        check((tmp / "menus" / "settings.json").exists(), "the options are saved")
        check(*_named(passed(play(binary, tmp / "menus", "menus2.script")),
                      "the options survive a restart and a new game"))

        old_save = tmp / "outdated"
        old_save.mkdir()
        (old_save / "save.json").write_text('{"version": 1, "pos": [0, 0, 0]}')
        ok, log = passed(play(binary, old_save, "probe.script"))
        check(ok and "the island has changed" in log,
              "a save from the first version starts a new game", log)
        check(len(list(old_save.glob("save.json.old-*"))) == 1,
              "the old-version save is kept")

        bad = tmp / "corrupt"
        bad.mkdir()
        (bad / "save.json").write_text('{"version": 1, "flags": [')
        (bad / "edits.vxw").write_bytes(b"not a world file")
        ok, log = passed(play(binary, bad, "probe.script"))
        check(ok and "setting it aside" in log, "a damaged save starts a new game", log)
        kept = sorted(p.name.split(".unreadable-")[0]
                      for p in bad.glob("*.unreadable-*"))
        check(kept == ["edits.vxw", "save.json"], "the damaged save is kept", str(kept))
        check(next(bad.glob("save.json.unreadable-*")).read_text().startswith('{"version"')
              if kept else False, "the damaged save is unchanged")

        ok, log = passed(play(binary, tmp / "resume", "probe.script",
                              extra=("--new-game",)))
        check(ok and "new game, saving to" in log, "--new-game starts over", log)

        code, log = play(binary, tmp / "none", scenery="LakesideHamlet")
        check(code != 0 and "game.json" in log,
              "a scenery without game.json fails clearly", log)

    after = snapshot()
    changed = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
    check(not changed, "the scenery folder is untouched", "\n".join(changed))

    print("game check: %s" % ("FAIL (%d)" % len(FAILURES) if FAILURES else "PASS"))
    return 1 if FAILURES else 0


def _named(result, what):
    ok, log = result
    return ok, what, log


if __name__ == "__main__":
    sys.exit(main())
