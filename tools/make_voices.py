#!/usr/bin/env python3
"""Speak a scenery's lines (audio/lines.json) with CosyVoice (cosyvoice-cli).

    python3 tools/make_voices.py --cli .../cosyvoice-cli --ggml .../ggml-dir \\
        --model .../CosyVoice3.gguf --tokenizer .../speech_tokenizer_v3.onnx \\
        --campplus .../campplus.onnx --voice player=ref.wav,ref.txt \\
        --voice radio=other.wav,other.txt [ids...]

Each speaker clones the voice of a short reference clip; its .txt holds the
words spoken in the clip. Neither the clips nor the model belong to the
repository, so every path is given on the command line. The "radio" speaker is
filtered to a narrow, noisy transmission, the "tape" speaker to an old cassette.
Needs ffmpeg.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# loudness of every spoken file, so lines and speakers match
LOUD = "loudnorm=I=-18:TP=-2:LRA=7"
TRIM = ("silenceremove=start_periods=1:start_threshold=-45dB,areverse,"
        "silenceremove=start_periods=1:start_threshold=-45dB,areverse")


def run(cmd, env=None):
    p = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if p.returncode:
        sys.exit("failed: %s\n%s" % (" ".join(cmd[:3]), (p.stdout + p.stderr)[-1500:]))


def load_lines(path):
    with open(path, encoding="utf-8") as fh:
        text = re.sub(r"^\s*//.*$", "", fh.read(), flags=re.M)
    return json.loads(text)["lines"]


def radio_filter(src, dst):
    """Narrow band, squashed, with static under it and at both ends."""
    graph = (
        "[0:a]%s,highpass=f=420,lowpass=f=2900,"
        "acompressor=threshold=-24dB:ratio=6:attack=5:release=80,"
        "volume=4dB,asoftclip=type=tanh,adelay=700,apad=pad_dur=0.9[v];"
        "anoisesrc=color=pink:amplitude=0.5:sample_rate=24000:seed=7,"
        "highpass=f=700,lowpass=f=3600,"
        "volume='if(lt(t,0.55),0.30,0.045+0.03*sin(7*t)*sin(2.3*t))':eval=frame[n];"
        "[v][n]amix=inputs=2:duration=first:normalize=0,%s[out]" % (TRIM, LOUD))
    run(["ffmpeg", "-y", "-loglevel", "error", "-i", src, "-filter_complex", graph,
         "-map", "[out]", "-ac", "1", "-ar", "24000", "-b:a", "64k", dst])


def tape_filter(src, dst):
    """An old cassette: dull, a little wow, hiss under it and before it starts."""
    graph = (
        "[0:a]%s,highpass=f=140,lowpass=f=5200,vibrato=f=1.3:d=0.018,"
        "acompressor=threshold=-20dB:ratio=3:attack=10:release=150,"
        "asoftclip=type=tanh,adelay=600,apad=pad_dur=0.8[v];"
        "anoisesrc=color=pink:amplitude=0.5:sample_rate=24000:seed=11,"
        "highpass=f=900,lowpass=f=7000,volume=0.028[n];"
        "[v][n]amix=inputs=2:duration=first:normalize=0,%s[out]" % (TRIM, LOUD))
    run(["ffmpeg", "-y", "-loglevel", "error", "-i", src, "-filter_complex", graph,
         "-map", "[out]", "-ac", "1", "-ar", "24000", "-b:a", "64k", dst])


def plain(src, dst):
    run(["ffmpeg", "-y", "-loglevel", "error", "-i", src, "-af", "%s,%s" % (TRIM, LOUD),
         "-ac", "1", "-ar", "24000", "-b:a", "64k", dst])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenery", default="LighthouseIsle")
    for name in ("cli", "ggml", "model", "tokenizer", "campplus"):
        ap.add_argument("--" + name, required=True)
    ap.add_argument("--backend", default="", help="GGML backend name (default: auto)")
    ap.add_argument("--voice", action="append", required=True,
                    metavar="SPEAKER=CLIP,TRANSCRIPT")
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--speed", type=float, default=1.0,
                    help="speech speed multiplier passed to cosyvoice-cli "
                         "(the RL model's default pace runs ~60 wpm; the "
                         "shipped Castaway lines sit at 90-140 wpm, ~2.0)")
    ap.add_argument("ids", nargs="*", help="lines to speak (default: all)")
    args = ap.parse_args()

    audio = os.path.join(ROOT, "scenery", args.scenery, "audio")
    out = os.path.join(audio, "voice")
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        [os.path.dirname(os.path.abspath(args.cli)), args.ggml,
         env.get("LD_LIBRARY_PATH", "")])
    base = [args.cli, "--backend-path", args.ggml]
    if args.backend:
        base += ["--backend", args.backend]

    with tempfile.TemporaryDirectory(prefix="vf_voices_") as tmp:
        prompts = {}
        for spec in args.voice:
            speaker, files = spec.split("=", 1)
            clip, transcript = files.split(",", 1)
            with open(transcript, encoding="utf-8") as fh:
                words = fh.read().strip()
            prompts[speaker] = os.path.join(tmp, speaker + ".gguf")
            run(base + ["--frontend-only", "--speech-tokenizer", args.tokenizer,
                        "--campplus", args.campplus, "--prompt-audio", clip,
                        "--prompt-text", words, "--prompt-speech-output",
                        prompts[speaker]], env)
        for line in load_lines(os.path.join(audio, "lines.json")):
            if args.ids and line["id"] not in args.ids:
                continue
            if line["speaker"] not in prompts:
                sys.exit("no --voice for speaker '%s'" % line["speaker"])
            raw = os.path.join(tmp, line["id"] + ".wav")
            run(base + ["--model", args.model, "--prompt-speech",
                        prompts[line["speaker"]], "--text", line["text"],
                        "--seed", str(args.seed), "--speed", str(args.speed),
                        "--output", raw], env)
            final = os.path.join(out, line["id"] + ".mp3")
            {"radio": radio_filter, "tape": tape_filter}.get(line["speaker"], plain)(
                raw, final)
            print("spoke", line["id"], "(%s)" % line["speaker"])


if __name__ == "__main__":
    main()
