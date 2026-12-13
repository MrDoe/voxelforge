#!/usr/bin/env python3
"""Kokoro TTS server for Sophia's free-form conversation (game_chat.cpp).

Kokoro-82M preset voices over localhost HTTP, same contract as
live_tts_server.py:
  POST /tts {"text": "...", "voice": "af_heart"} -> audio/wav bytes
  POST /health -> ok
Run with the kokoro venv:
  ~/.venvs/kokoro/bin/python tools/kokoro_tts_server.py
Env: LIVE_TTS_PORT (default 18768), LIVE_TTS_VOICE (default "af_heart").
Needs libespeak-ng for the phonemizer (present on this machine).
"""
import io
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np
import soundfile as sf
import torch
from kokoro import KPipeline

PORT = int(os.environ.get("LIVE_TTS_PORT", "18768"))
DEFAULT_VOICE = os.environ.get("LIVE_TTS_VOICE", "af_heart")
SR = 24000

_pipe = KPipeline(lang_code="a",
                  device="cuda" if torch.cuda.is_available() else "cpu")
print(f"kokoro-tts ready port={PORT}", flush=True)


def _wav_bytes(text, voice):
    chunks = list(_pipe(text, voice=voice, speed=1.0))
    if not chunks:
        raise RuntimeError("kokoro produced no audio")
    audio = np.concatenate([np.asarray(c.audio, dtype=np.float32).ravel()
                            for c in chunks])
    buf = io.BytesIO()
    sf.write(buf, audio, SR, format="WAV")
    return buf.getvalue()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _json_body(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        raw = self.rfile.read(n) if n else b"{}"
        try:
            return json.loads(raw.decode("utf-8", "replace") or "{}")
        except Exception:
            return {}

    def _ok(self, body, ctype="application/json"):
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/health"):
            self._ok(b"ok")
        else:
            self.send_response(404)
            self.end_headers()

    def do_POST(self):
        if self.path.startswith("/health"):
            self._ok(b"ok")
            return
        if not self.path.startswith("/tts"):
            self.send_response(404)
            self.end_headers()
            return
        payload = self._json_body()
        text = str(payload.get("text", "")).strip()
        if not text:
            self.send_response(400)
            self.end_headers()
            return
        voice = str(payload.get("voice") or DEFAULT_VOICE)
        try:
            body = _wav_bytes(text, voice)
        except Exception as e:
            self._ok(json.dumps({"error": str(e)}).encode())
            return
        self._ok(body, "audio/wav")


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
