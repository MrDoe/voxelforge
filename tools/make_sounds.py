#!/usr/bin/env python3
"""Build a scenery's sound effects and music from downloaded source files.

    python3 tools/make_sounds.py --source DIR [--music-source DIR]

DIR holds what the download links in audio/CREDITS.md give:
    packs/impact-sounds, packs/rpg-audio, packs/interface-sounds (unzipped)
    raw/wave_01.flac .. wave_04.flac, gull_1.wav .. gull_4.wav,
    raw/sheep.flac, goat_a.wav, goat_herd.wav
Effects become mono 44.1 kHz FLAC (positions are added by the game), music
becomes stereo MP3 at a low, even loudness. Needs ffmpeg.
"""
import argparse
import glob
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RATE = 44100


def ffmpeg(*args):
    p = subprocess.run(["ffmpeg", "-y", "-loglevel", "error", *args],
                       capture_output=True, text=True)
    if p.returncode:
        sys.exit("ffmpeg failed: %s\n%s" % (" ".join(args), p.stderr[-800:]))


def peak_db(src, filters):
    p = subprocess.run(["ffmpeg", "-hide_banner", "-i", src, "-af",
                        (filters + "," if filters else "") + "volumedetect",
                        "-ac", "1", "-f", "null", "-"], capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if "max_volume" in line:
            return float(line.split("max_volume:")[1].split("dB")[0])
    sys.exit("cannot measure " + src)


def effect(src, dst, peak=-3.0, filters="", fade=0.02):
    """Mono FLAC with its loudest sample at `peak` dB and a short fade out."""
    chain = ["aformat=channel_layouts=mono"] + ([filters] if filters else [])
    gain = peak - peak_db(src, ",".join(chain))
    chain += ["volume=%.2fdB" % gain, "areverse", "afade=d=%.3f" % fade, "areverse"]
    ffmpeg("-i", src, "-af", ",".join(chain), "-ar", str(RATE), "-ac", "1",
           "-sample_fmt", "s16", dst)


def barn_doors(sfx):
    """The barn's doors: a creak slowed and deepened for the swing, and for
    shutting a deep thud with the latch falling after it."""
    low = "asetrate=%d,aresample=%d" % (int(RATE * 0.66), RATE)
    effect(os.path.join(sfx, "creak_1.flac"), os.path.join(sfx, "barn_open.flac"), -6.0,
           filters=low, fade=0.1)
    tmp = os.path.join(sfx, "barn_shut.mix.wav")
    ffmpeg("-i", os.path.join(sfx, "land_1.flac"), "-i", os.path.join(sfx, "click.flac"),
           "-filter_complex", "[0:a]asetrate=%d,aresample=%d[t];[1:a]adelay=90,volume=0.5[c];"
           "[t][c]amix=inputs=2:duration=longest:normalize=0" % (int(RATE * 0.6), RATE),
           "-ac", "1", tmp)
    effect(tmp, os.path.join(sfx, "barn_shut.flac"), -5.0)
    os.remove(tmp)


def waves_loop(waves, dst):
    """The shore recordings joined into one seamless loop: neighbours are
    cross-faded, and the tail is folded onto the start."""
    fade = 0.8
    inputs = []
    for w in waves + waves[:1]:
        inputs += ["-i", w]
    graph, last = [], "0:a"
    for i in range(1, len(waves) + 1):
        graph.append("[%s][%d:a]acrossfade=d=%.2f:c1=qsin:c2=qsin[x%d]" % (last, i, fade, i))
        last = "x%d" % i
    tmp = dst + ".join.wav"
    ffmpeg(*inputs, "-filter_complex", ";".join(graph), "-map", "[%s]" % last,
           "-ac", "1", "-ar", str(RATE), tmp)
    # the joined file starts and ends with the first wave: cut at the same
    # moment of it on both sides, so the last sample leads into the first
    first = float(subprocess.run(
        ["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of",
         "csv=p=0", waves[0]], capture_output=True, text=True, check=True).stdout)
    total = float(subprocess.run(
        ["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of",
         "csv=p=0", tmp], capture_output=True, text=True, check=True).stdout)
    cut = first / 2.0
    effect(tmp, dst, peak=-6.0, filters="atrim=%.4f:%.4f,asetpts=PTS-STARTPTS"
           % (cut, total - first + cut), fade=0.001)
    os.remove(tmp)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default="LighthouseIsle")
    ap.add_argument("--source", required=True)
    ap.add_argument("--music-source", help="folder with the three music files")
    args = ap.parse_args()
    out = os.path.join(ROOT, "scenery", args.scenery, "audio")
    sfx = os.path.join(out, "sfx")
    os.makedirs(sfx, exist_ok=True)

    def src(*parts):
        path = os.path.join(args.source, *parts)
        if not os.path.exists(path):
            sys.exit("missing source " + path)
        return path

    def impact(name, i):
        return src("packs", "impact-sounds", "Audio", "%s_%03d.ogg" % (name, i))

    def rpg(name):
        return src("packs", "rpg-audio", "Audio", name + ".ogg")

    def ui(name):
        return src("packs", "interface-sounds", "Audio", name + ".ogg")

    # footsteps: snow crunches like dry sand
    for out_name, pack, peak in (("step_grass", "footstep_grass", -8.0),
                                 ("step_wood", "footstep_wood", -8.0),
                                 ("step_stone", "footstep_concrete", -9.0),
                                 ("step_sand", "footstep_snow", -9.0)):
        for i in range(4):
            effect(impact(pack, i), os.path.join(sfx, "%s_%d.flac" % (out_name, i + 1)), peak)
    for i in range(3):
        effect(impact("impactSoft_medium", i), os.path.join(sfx, "land_%d.flac" % (i + 1)), -8.0)
        effect(impact("impactSoft_heavy", i), os.path.join(sfx, "dig_%d.flac" % (i + 1)), -5.0)
    for i, name in enumerate(("handleSmallLeather", "handleSmallLeather2", "cloth2"), 1):
        effect(rpg(name), os.path.join(sfx, "pickup_%d.flac" % i), -5.0)
    effect(rpg("handleCoins"), os.path.join(sfx, "key.flac"), -6.0)
    effect(rpg("metalLatch"), os.path.join(sfx, "unlock.flac"), -4.0)
    effect(rpg("doorOpen_1"), os.path.join(sfx, "door.flac"), -3.0)
    for i in range(1, 4):
        effect(rpg("creak%d" % i), os.path.join(sfx, "creak_%d.flac" % i), -6.0)
    effect(impact("impactMetal_heavy", 0), os.path.join(sfx, "cog_fit.flac"), -4.0)
    barn_doors(sfx)
    effect(ui("click_001"), os.path.join(sfx, "click.flac"), -10.0)

    for i in range(1, 5):
        effect(src("raw", "gull_%d.wav" % i), os.path.join(sfx, "gull_%d.flac" % i), -4.0,
               fade=0.1)
    # one sheep recording, heard as three animals
    for i, pitch in enumerate((0.88, 1.0, 1.12), 1):
        effect(src("raw", "sheep.flac"), os.path.join(sfx, "sheep_%d.flac" % i), -4.0,
               filters="asetrate=%d,aresample=%d" % (int(RATE * pitch), RATE))
    effect(src("raw", "goat_a.wav"), os.path.join(sfx, "goat_1.flac"), -4.0)
    for i, pitch in enumerate((0.9, 1.1), 2):
        effect(src("raw", "goat_a.wav"), os.path.join(sfx, "goat_%d.flac" % i), -4.0,
               filters="aresample=%d,asetrate=%d,aresample=%d" % (RATE, int(RATE * pitch), RATE))
    waves_loop([src("raw", "wave_%02d.flac" % i) for i in range(1, 5)],
               os.path.join(sfx, "waves.flac"))
    print("effects:", len(glob.glob(os.path.join(sfx, "*.flac"))))

    if args.music_source:
        music = os.path.join(out, "music")
        os.makedirs(music, exist_ok=True)
        # file name endings of the chosen versions on suno.com
        for name, ending in (("title", "_2194"), ("explore", "_ecaa"), ("win", "_796d")):
            found = glob.glob(os.path.join(args.music_source, "*Castaway*%s.m4a" % ending))
            if len(found) != 1:
                sys.exit("expected one music file ending %s, found %d" % (ending, len(found)))
            ffmpeg("-i", found[0], "-af",
                   "loudnorm=I=-23:TP=-3:LRA=11,afade=d=1.5,areverse,afade=d=3,areverse",
                   "-ar", str(RATE), "-ac", "2", "-b:a", "128k",
                   os.path.join(music, name + ".mp3"))
            print("music:", name)


if __name__ == "__main__":
    main()
