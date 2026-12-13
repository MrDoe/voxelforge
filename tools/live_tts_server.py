#!/usr/bin/env python3
"""Live TTS server for Sophia's free-form conversation (game_chat.cpp).

Chatterbox (GPU) voice clone of the Clio reference, served over localhost
HTTP:  POST /tts {"text": "..."} -> audio/wav bytes;  POST /health -> ok.
The model stays resident so per-reply latency is generation only (~5 s
for a short line on the RTX 4090). The Perth watermarker in the installed
perth package is broken (attribute is None), so swap in the dummy one —
this server is local-only and the watermark is not wanted in-game anyway.

Env: LIVE_TTS_PORT (default 18765), LIVE_TTS_REF (reference wav, default
the Clio clip under ~/tts_test/output/breeze_voices/clio/ref.wav).
"""
import io
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import perth

perth.PerthImplicitWatermarker = perth.DummyWatermarker

import torch
import torchaudio
from chatterbox.tts import ChatterboxTTS

PORT = int(os.environ.get("LIVE_TTS_PORT", "18765"))
REF = os.environ.get(
    "LIVE_TTS_REF",
    os.path.expanduser("~/tts_test/output/breeze_voices/clio/ref.wav"),
)

_model = ChatterboxTTS.from_pretrained(device="cuda")
print(f"live-tts ready port={PORT} ref={REF}", flush=True)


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

    def do_GET(self):
        if self.path.startswith("/health"):
            body = b"ok"
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

    def do_POST(self):
        if self.path.startswith("/health"):
            body = b"ok"
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if not self.path.startswith("/tts"):
            self.send_response(404)
            self.end_headers()
            return
        text = str(self._json_body().get("text", "")).strip()
        if not text:
            self.send_response(400)
            self.end_headers()
            return
        try:
            wav = _model.generate(
                text, audio_prompt_path=REF, exaggeration=0.55
            )
            buf = io.BytesIO()
            torchaudio.save(buf, wav, _model.sr, format="wav")
            body = buf.getvalue()
        except Exception as e:  # keep the game informed, not hung
            body = json.dumps({"error": str(e)}).encode()
            self.send_response(500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(200)
        self.send_header("Content-Type", "audio/wav")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
