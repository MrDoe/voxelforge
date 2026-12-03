#!/usr/bin/env python3
"""Scene check: the taste half of the visual loop.

Renders the declared cameras at the declared hours on the sun's analytic arc,
lays every render next to its reference photos, writes per-hour contact sheets
plus one cycle sheet (cameras x hours), and a report with real numbers.

This is world-taste's contact-sheet ritual made native to voxelforge:
`--shotlist` renders every camera under ONE world load, and `VF_TEST_SUN_TIME`
pins the hour without touching any scenery file. The existing gates
(visual_check.py, night_check.py, fog_check.py) answer "is the render broken";
this tool answers "does this look like the place, at this hour".

Config: scenery/<name>/check.json

    {
      "width": 640, "height": 360,
      "renderFlags": "8223",
      "cameras": [
        {"name": "hero",   "pos": [49.5, 53.4, 27.6], "target": [78.2, 57.0, 43.6]},
        {"name": "ground", "pos": [ ... ],            "target": [ ... ]}
      ],
      "hours": {
        "golden": "17:00",
        "sunset": "17:55",
        "dusk":   "18:25",
        "night":  "20:00"
      }
    }

Reference photos are looked up, in order, under
  refs/<camera>/<hour>/ , refs/<camera>-<hour>/ , refs/<camera>/
(any of .jpg/.jpeg/.png/.webp). Nothing is written outside the run folder.

Usage:
  tools/scene_check.py --scenery LighthouseIsle
  tools/scene_check.py --scenery LighthouseIsle --hours golden,dusk
  tools/scene_check.py --scenery LighthouseIsle --camera hero --width 960 --height 540

Every run gets a fresh .scene-check/run-*/ (earlier runs are kept). Exit code 1
only when a declared shot is missing or blank -- "look at" items are judgement
calls for the person with the contact sheet, never an automatic pass/fail.
"""
import argparse
import datetime as dt
import json
import os
import re
import subprocess
import sys

try:
    from PIL import Image, ImageDraw, ImageOps, ImageStat
except ImportError:  # pragma: no cover - environment guard
    sys.exit("Pillow is required: python3 -m pip install pillow")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(ROOT, "build", "voxelforge")
IMAGE_EXT = (".jpg", ".jpeg", ".png", ".webp")
THUMB = (480, 270)
PAD = 8
LABEL_H = 20
TITLE_H = 34


# ---------------------------------------------------------------- config ----
def find_scenery(name):
    if name:
        return name
    env = os.environ.get("VF_SCENERY")
    if env:
        return env
    last = os.path.join(ROOT, "scenery", "last.json")
    if os.path.exists(last):
        try:
            with open(last) as f:
                return json.load(f).get("name", "LakesideHamlet")
        except (OSError, ValueError):
            pass
    return "LakesideHamlet"


def load_config(path):
    if not os.path.exists(path):
        sys.exit(
            "no check config at %s\n"
            "Create one with cameras and hours (see the docstring)." % path
        )
    with open(path) as f:
        cfg = json.load(f)
    if not cfg.get("cameras"):
        sys.exit("%s: 'cameras' is empty" % path)
    if not cfg.get("hours"):
        sys.exit("%s: 'hours' is empty (label -> HH:MM)" % path)
    return cfg


def parse_hhmm(text):
    m = re.fullmatch(r"(\d{1,2}):(\d{2})", str(text).strip())
    if not m or not (0 <= int(m.group(1)) < 24 and 0 <= int(m.group(2)) < 60):
        sys.exit("bad hour %r (want HH:MM)" % (text,))
    return "%02d:%s" % (int(m.group(1)), m.group(2))


# ---------------------------------------------------------------- render ----
def render_hour(binary, scenery, run_dir, hour_key, hour_hhmm, cameras,
                width, height, mode, flags, timeout):
    shots_dir = os.path.join(run_dir, "shots", hour_key)
    os.makedirs(shots_dir, exist_ok=True)
    listfile = os.path.join(run_dir, "shotlist-%s.txt" % hour_key)
    with open(listfile, "w") as f:
        f.write("# path camx camy camz tx ty tz\n")
        for cam in cameras:
            p = os.path.join(shots_dir, cam["name"] + ".ppm")
            x, y, z = cam["pos"]
            tx, ty, tz = cam["target"]
            f.write("%s %g %g %g %g %g %g\n" % (p, x, y, z, tx, ty, tz))

    env = dict(os.environ)
    env["VF_SCENERY"] = scenery
    env["VF_NO_OVERLAY"] = "1"  # never touch someone's paint session
    env["VF_OVERLAY_PATH"] = os.path.join(run_dir, "scratch-overlay.vxw")
    env["VF_TEST_SUN_TIME"] = hour_hhmm
    if flags:
        env["VF_RENDER_FLAGS"] = str(flags)

    cmd = [binary, "--shotlist", listfile,
           "--width", str(width), "--height", str(height),
           "--mode", mode]
    print("  [%s] %s -> %s" % (hour_key, " ".join(cmd[1:3]), shots_dir))
    try:
        r = subprocess.run(cmd, env=env, capture_output=True, text=True,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        print("    TIMEOUT after %ss" % timeout, file=sys.stderr)
        return {}
    if r.returncode != 0:
        tail = "\n".join(r.stderr.strip().splitlines()[-6:])
        print("    rc=%d\n%s" % (r.returncode, tail), file=sys.stderr)
    out = {}
    for cam in cameras:
        p = os.path.join(shots_dir, cam["name"] + ".ppm")
        if os.path.exists(p) and os.path.getsize(p) > 0:
            out[cam["name"]] = p
        else:
            print("    MISSING %s" % p, file=sys.stderr)
    return out


# --------------------------------------------------------------- metrics ----
def metrics(path_or_img):
    img = path_or_img
    if isinstance(img, str):
        img = Image.open(img)
    im = img.convert("RGB").resize((320, 180), Image.LANCZOS)
    gray = im.convert("L")
    stat = ImageStat.Stat(gray)
    hist = gray.histogram()
    total = float(sum(hist)) or 1.0
    sat = ImageStat.Stat(im.convert("HSV").getchannel("S")).mean[0] / 255.0
    px = list(im.getdata())
    green = sum(1 for r, g, b in px if g > r + 8 and g > b + 8) / float(len(px))
    return {
        "luma": stat.mean[0],
        "contrast": stat.stddev[0],
        "sat": sat,
        "near_black": sum(hist[:30]) / total,
        "green": green,
    }


def ref_images(refs_root, camera, hour_key):
    for cand in (os.path.join(refs_root, camera, hour_key),
                 os.path.join(refs_root, "%s-%s" % (camera, hour_key)),
                 os.path.join(refs_root, camera)):
        if not os.path.isdir(cand):
            continue
        files = sorted(f for f in os.listdir(cand)
                       if f.lower().endswith(IMAGE_EXT))
        if files:
            return [os.path.join(cand, f) for f in files]
    return []


# ----------------------------------------------------------------- sheets ----
def thumb(path_or_img):
    img = path_or_img
    if isinstance(img, str):
        img = Image.open(img)
    return ImageOps.fit(img.convert("RGB"), THUMB, Image.LANCZOS)


def label(im, text, xy, fill=(235, 235, 235)):
    ImageDraw.Draw(im).text(xy, text, fill=fill)


def placeholder(text):
    im = Image.new("RGB", THUMB, (28, 30, 34))
    label(im, text, (PAD, THUMB[1] // 2 - 6), (120, 124, 130))
    return im


def hour_sheet(scenery, hour_key, hour_hhmm, cameras, renders, refs_root, out_path):
    cols = 1 + max(1, max((len(ref_images(refs_root, c["name"], hour_key))
                           for c in cameras), default=0))
    cols = min(cols, 3)  # render + at most two refs per camera
    w = cols * THUMB[0] + (cols + 1) * PAD
    h = TITLE_H + len(cameras) * (THUMB[1] + LABEL_H + PAD) + PAD
    sheet = Image.new("RGB", (w, h), (16, 17, 20))
    label(sheet, "%s scene check  %s  (%s)" % (scenery, hour_key, hour_hhmm),
          (PAD, 10))
    y = TITLE_H
    for cam in cameras:
        name = cam["name"]
        label(sheet, cam["name"], (PAD, y))
        y += LABEL_H
        x = PAD
        render = renders.get(name)
        sheet.paste(thumb(render) if render else placeholder("no shot"), (x, y))
        x += THUMB[0] + PAD
        refs = ref_images(refs_root, name, hour_key)[: cols - 1]
        for i in range(cols - 1):
            if i < len(refs):
                sheet.paste(thumb(refs[i]), (x, y))
                label(sheet, os.path.basename(refs[i])[:52], (x + 2, y + 2),
                      (255, 255, 255))
            else:
                sheet.paste(placeholder("no ref"), (x, y))
            x += THUMB[0] + PAD
        y += THUMB[1] + PAD
    sheet.save(out_path)
    return out_path


def cycle_sheet(scenery, cameras, hours, all_renders, out_path):
    w = 220 + len(hours) * (THUMB[0] + PAD)
    h = TITLE_H + len(cameras) * (THUMB[1] + PAD)
    sheet = Image.new("RGB", (w, h), (16, 17, 20))
    label(sheet, "cycle: cameras x hours (renders only) -- %s" % scenery, (PAD, 10))
    x = 220
    for hour_key, hour_hhmm in hours:
        label(sheet, "%s  %s" % (hour_key, hour_hhmm), (x, 10))
        x += THUMB[0] + PAD
    y = TITLE_H
    for cam in cameras:
        label(sheet, cam["name"], (PAD, y + THUMB[1] // 2 - 6))
        x = 220
        for hour_key, _ in hours:
            p = all_renders.get(hour_key, {}).get(cam["name"])
            sheet.paste(thumb(p) if p else placeholder("no shot"), (x, y))
            x += THUMB[0] + PAD
        y += THUMB[1] + PAD
    sheet.save(out_path)
    return out_path


# ----------------------------------------------------------------- report ----
def fmt(v, digits=2):
    return ("%." + str(digits) + "f") % v


def write_report(path, scenery, cfg, run_dir, hours, all_renders, refs_root,
                 missing):
    lines = []
    lines.append("# scene check -- %s" % scenery)
    lines.append("")
    lines.append("Run: `%s`" % run_dir)
    lines.append("")
    lines.append("Cameras: %s" % ", ".join(c["name"] for c in cfg["cameras"]))
    lines.append("Hours: %s" % ", ".join("%s %s" % (k, v) for k, v in hours))
    lines.append("")
    if missing:
        lines.append("## Must fix")
        for m in missing:
            lines.append("- %s" % m)
        lines.append("")
    else:
        lines.append("## Must fix")
        lines.append("- none: every declared shot rendered.")
        lines.append("")
    lines.append("## Numbers (look at, do not chase)")
    lines.append("")
    lines.append("| hour | camera | luma | contrast | sat | near-black % | green % | ref luma | ref sat |")
    lines.append("|---|---|---|---|---|---|---|---|---|")
    for hour_key, _ in hours:
        for cam in cfg["cameras"]:
            name = cam["name"]
            p = all_renders.get(hour_key, {}).get(name)
            if not p:
                continue
            m = metrics(p)
            refs = ref_images(refs_root, name, hour_key)
            if refs:
                rm = [metrics(r) for r in refs]
                rl = sum(x["luma"] for x in rm) / len(rm)
                rs = sum(x["sat"] for x in rm) / len(rm)
                refc = (fmt(rl, 1), fmt(rs, 2))
            else:
                refc = ("-", "-")
            lines.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
                hour_key, name, fmt(m["luma"], 1), fmt(m["contrast"], 1),
                fmt(m["sat"], 2), fmt(100 * m["near_black"], 1),
                fmt(100 * m["green"], 1), refc[0], refc[1]))
    lines.append("")
    lines.append("## How to use this")
    lines.append("")
    lines.append("1. Open the per-hour contact sheets next to their refs and "
                 "the cycle sheet.")
    lines.append("2. Name every difference (shadow tint, fog, greens, scale, "
                 "empty foreground).")
    lines.append("3. Fix the biggest one, run again. Two rounds per system, "
                 "then change approach.")
    lines.append("")
    lines.append("Structural gates stay in tests/ (visual_check, night_check, "
                 "fog_check); this sheet is judgement, not regression.")
    with open(path, "w") as f:
        f.write("\n".join(lines))


# ------------------------------------------------------------------- main ----
def main():
    ap = argparse.ArgumentParser(description="contact-sheet check for a scenery")
    ap.add_argument("--scenery", help="scenery name (default: VF_SCENERY / last used)")
    ap.add_argument("--config", help="check.json path (default: scenery/<name>/check.json)")
    ap.add_argument("--binary", default=DEFAULT_BIN)
    ap.add_argument("--out", default=os.path.join(ROOT, ".scene-check"))
    ap.add_argument("--width", type=int, help="render width (config wins when omitted)")
    ap.add_argument("--height", type=int, help="render height (config wins when omitted)")
    ap.add_argument("--mode", default="splat", choices=("splat", "svo"))
    ap.add_argument("--hours", help="comma-separated hour labels to render")
    ap.add_argument("--camera", action="append", help="camera name to include (repeatable)")
    ap.add_argument("--timeout", type=int, default=900, help="per-world-load timeout, s")
    args = ap.parse_args()

    scenery = find_scenery(args.scenery)
    cfg_path = args.config or os.path.join(ROOT, "scenery", scenery, "check.json")
    cfg = load_config(cfg_path)
    cameras = cfg["cameras"]
    if args.camera:
        cameras = [c for c in cameras if c["name"] in args.camera]
        if not cameras:
            sys.exit("no camera matched %s" % args.camera)
    hours = [(k, parse_hhmm(v)) for k, v in cfg["hours"].items()]
    if args.hours:
        want = [h.strip() for h in args.hours.split(",") if h.strip()]
        hours = [h for h in hours if h[0] in want]
        unknown = set(want) - {h[0] for h in hours}
        if unknown:
            sys.exit("unknown hour label(s): %s" % ", ".join(sorted(unknown)))
    width = args.width or int(cfg.get("width", 640))
    height = args.height or int(cfg.get("height", 360))
    flags = cfg.get("renderFlags", "8223")
    refs_root = os.path.join(ROOT, "scenery", scenery, cfg.get("refs", "refs"))

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    run_dir = os.path.join(args.out, "run-" + stamp)
    os.makedirs(run_dir, exist_ok=True)
    print("scene check: %s  (%dx%d, %s)" % (scenery, width, height, args.mode))
    print("config: %s" % cfg_path)

    all_renders, missing = {}, []
    for hour_key, hhmm in hours:
        all_renders[hour_key] = render_hour(
            args.binary, scenery, run_dir, hour_key, hhmm, cameras,
            width, height, args.mode, flags, args.timeout)
        for cam in cameras:
            if cam["name"] not in all_renders[hour_key]:
                missing.append("%s at %s (%s): no shot" % (cam["name"], hour_key, hhmm))

    if missing:
        # Blank renders are a must-fix too (a shot that rendered sky-only is
        # the classic silent failure after a scenery re-author).
        for hour_key, _ in hours:
            for cam in cameras:
                p = all_renders.get(hour_key, {}).get(cam["name"])
                if not p:
                    continue
                m = metrics(p)
                if m["contrast"] < 0.5:
                    missing.append("%s at %s: near-solid frame (contrast %s)"
                                   % (cam["name"], hour_key, fmt(m["contrast"])))

    sheets = []
    for hour_key, hhmm in hours:
        out = os.path.join(run_dir, "contact-%s.png" % hour_key)
        sheets.append(hour_sheet(scenery, hour_key, hhmm, cameras,
                                 all_renders[hour_key], refs_root, out))
    sheets.append(cycle_sheet(scenery, cameras, hours, all_renders,
                              os.path.join(run_dir, "cycle.png")))

    report = os.path.join(run_dir, "report.md")
    write_report(report, scenery, cfg, run_dir, hours, all_renders, refs_root,
                 missing)

    print("")
    for s in sheets:
        print("sheet:  %s" % s)
    print("report: %s" % report)
    if missing:
        print("\nMUST FIX:")
        for m in missing:
            print("  - %s" % m)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
