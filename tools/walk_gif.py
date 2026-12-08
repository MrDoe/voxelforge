#!/usr/bin/env python3
"""An animated GIF of an animal's gait, as the game moves it.

Renders the animation studio frame by frame (fixed time step, so the GIF runs
in real time) with the footfall diagram under the picture.

    tools/walk_gif.py micro/isle_sheep_1.glb out.gif [--action walk] [--seconds 6]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
FPS = 15  # --shotlist renders 4 frames a view at 1/60 s each
LEGS = ("hind left", "front left", "hind right", "front right")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("layer")
    ap.add_argument("out")
    ap.add_argument("--scenery", default="LighthouseIsle")
    ap.add_argument("--seconds", type=float, default=6.0)
    ap.add_argument("--width", type=int, default=640)
    args = ap.parse_args()
    height = args.width * 9 // 16
    frames = int(args.seconds * FPS)
    lead = 2 * FPS  # the animal sets off before the recording starts

    with tempfile.TemporaryDirectory(prefix="vf_gif_") as tmp:
        shots = Path(tmp) / "shots.txt"
        shots.write_text("".join(f"{tmp}/{i:04d}.ppm 0 1 3 0 0 0\n"
                                 for i in range(lead + frames)))
        env = dict(os.environ, VF_NO_AUDIO="1", VF_FIXED_STEP="1", VF_TEST_STUDIO_FOLLOW="1",
                   VF_OVERLAY_PATH=f"{tmp}/overlay.vxw")
        run = subprocess.run(
            [str(ROOT / "build" / "voxelforge"), "--scenery", args.scenery, "--anim",
             "--anim-layer", args.layer, "--shotlist", str(shots),
             "--width", str(args.width), "--height", str(height)],
            cwd=ROOT, env=env, capture_output=True, text=True, timeout=900)
        down = [int(m) for m in re.findall(r"studio: footfall [\d.]+ (\d+)", run.stdout + run.stderr)]
        if run.returncode or not down:
            raise SystemExit(run.stdout[-2000:] + run.stderr[-2000:])

        row, label = 14, 80
        pictures = []
        for i in range(lead, lead + frames):
            shot = Image.open(f"{tmp}/{i:04d}.ppm").convert("RGB")
            page = Image.new("RGB", (args.width, height + 4 * row + 10), (16, 19, 26))
            page.paste(shot, (0, 0))
            d = ImageDraw.Draw(page)
            now = min(len(down) - 1, 4 * i + 3)  # the sample this picture shows
            span = 4 * FPS * 4                   # four seconds of samples
            for leg, name in enumerate(LEGS):
                y = height + 6 + leg * row
                d.text((6, y), name, fill=(170, 180, 196))
                for x in range(label, args.width - 6):
                    s = now - int((args.width - 7 - x) * span / (args.width - 6 - label))
                    on = s >= 0 and down[s] >> leg & 1
                    d.line([(x, y + 1), (x, y + row - 4)],
                           fill=((232, 164, 84) if leg % 2 == 0 else (110, 180, 232)) if on else (34, 40, 52))
            pictures.append(page)
    palette = pictures[len(pictures) // 2].quantize(colors=255, method=Image.Quantize.MEDIANCUT)
    gif = [p.quantize(palette=palette, dither=Image.Dither.FLOYDSTEINBERG) for p in pictures]
    gif[0].save(args.out, save_all=True, append_images=gif[1:], loop=0,
                duration=round(1000 / FPS), optimize=True)
    print(f"{args.out}: {len(gif)} frames at {FPS} fps, {os.path.getsize(args.out) / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
