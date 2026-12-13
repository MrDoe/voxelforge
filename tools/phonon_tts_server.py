#!/usr/bin/env python3
"""Phonon TTS server for Sophia's free-form conversation (game_chat.cpp).

Phonon 31M (gradium/phonon-31m-en, Apache-2.0) preset voices over
localhost HTTP, same contract as live_tts_server.py:
  POST /tts {"text": "...", "voice": "Zoey"} -> audio/wav bytes
  POST /health -> ok
The model (q8 GGUF via the `ptts` runtime) stays resident; generation
streams internally but the reply is short, so the full wav is returned
per request. Run with the phonon venv:
  ~/.venvs/phonon/bin/python tools/phonon_tts_server.py
Env: LIVE_TTS_PORT (default 18767), LIVE_TTS_VOICE (default "Zoey").
"""
import io
import json
import os
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np
import ptts

PORT = int(os.environ.get("LIVE_TTS_PORT", "18767"))
DEFAULT_VOICE = os.environ.get("LIVE_TTS_VOICE", "Zoey")

_tts = ptts.TTS("hf://gradium/phonon-31m-en", lang="en", quant="q8")
print(f"phonon-tts ready port={PORT}", flush=True)


def _wav_bytes(text, voice):
    with _tts.stream(text, voice=voice) as audio:
        sr = audio.sample_rate
        chunks = [np.asarray(c, dtype=np.float32).ravel() for c in audio]
    pcm = np.concatenate(chunks) if chunks else np.zeros(0, dtype=np.float32)
    ints = np.clip(pcm * 32767.0, -32768, 32767).astype(np.int16)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(int(sr))
        w.writeframes(ints.tobytes())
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
