"""Supertonic 3 F1 behind an authenticated loopback PCM endpoint."""

import argparse
from hmac import compare_digest
import json
import os
from pathlib import Path
import socket
import sys
from threading import Thread

import numpy as np
import soxr
from starlette.requests import ClientDisconnect, Request
from starlette.responses import Response
from supertonic_server.config import Settings
from supertonic_server.server import build_app
import uvicorn

ROUTE = "/v1/audio/speech"
SOURCE_RATE = 44100
OUTPUT_RATE = 24000


class SpeechService:
    def __init__(self, model_dir, token):
        self.token = token.encode("ascii")
        self.upstream = build_app(Settings(
            _env_file=None, host="127.0.0.1", model_name="supertonic-3", model_dir=model_dir,
            auto_download=False, device="cpu", intra_op_threads=4, inter_op_threads=1,
            default_voice="F1", default_total_steps=8, cors_allow_origins=[], serve_ui=False, ws_enabled=False,
        ))

    async def __call__(self, scope, receive, send):
        if scope["type"] == "lifespan":
            await self.upstream(scope, receive, send)
            return
        request = Request(scope, receive=receive)
        if request.method != "POST" or request.url.path != ROUTE:
            await Response(status_code=404)(scope, receive, send)
            return
        if "origin" in request.headers or not compare_digest(
            request.headers.get("authorization", "").encode("latin-1"), b"Bearer " + self.token
        ):
            await Response(status_code=401)(scope, receive, send)
            return
        try:
            message = bytearray()
            async for block in request.stream():
                if len(message) + len(block) > 8192:
                    await Response(status_code=413)(scope, receive, send)
                    return
                message.extend(block)
            fields = json.loads(message)
            phrase = fields["input"]
            language = {"russian": "ru", "english": "en"}[fields["language"]]
            if (not isinstance(phrase, str) or not phrase.strip() or len(phrase.encode()) > 2048
                    or fields["voice"] not in ("F1", "serena") or fields["response_format"] != "pcm"):
                raise ValueError("invalid speech request")
        except ClientDisconnect:
            return
        except (ValueError, KeyError, TypeError):
            await Response(status_code=400)(scope, receive, send)
            return

        upstream_body = json.dumps({
            "model": "supertonic-3", "input": phrase, "lang": language, "voice": "F1",
            "response_format": "pcm", "total_steps": 8,
        }).encode()
        forwarded = False
        resampler = None

        async def receive_speech():
            nonlocal forwarded
            if not forwarded:
                forwarded = True
                return {"type": "http.request", "body": upstream_body, "more_body": False}
            return await receive()

        async def send_pcm(message):
            nonlocal resampler
            if message["type"] == "http.response.start" and message["status"] == 200:
                headers = dict(message["headers"])
                if (headers.get(b"content-type", b"").lower() != b"audio/l16"
                        or headers.get(b"x-sample-rate") != b"44100"
                        or headers.get(b"x-audio-encoding") != b"pcm_s16le_44100_1ch"):
                    raise ValueError("unexpected Supertonic PCM format")
                resampler = soxr.ResampleStream(SOURCE_RATE, OUTPUT_RATE, 1, dtype="int16", quality="HQ")
                headers.pop(b"content-length", None)
                headers[b"content-type"] = b"audio/pcm"
                headers[b"x-sample-rate"] = b"24000"
                headers[b"x-pcm-format"] = b"s16le"
                headers[b"x-audio-encoding"] = b"pcm_s16le_24000_1ch"
                headers[b"x-machine-generated"] = b"true"
                message = dict(message, headers=list(headers.items()))
            elif message["type"] == "http.response.body" and resampler is not None:
                samples = np.frombuffer(message.get("body", b""), dtype="<i2")
                pcm = resampler.resample_chunk(samples, last=not message.get("more_body", False))
                message = dict(message, body=pcm.astype("<i2", copy=False).tobytes())
            await send(message)

        headers = [(key, value) for key, value in scope["headers"]
                   if key not in (b"authorization", b"content-length", b"content-type")]
        headers.append((b"content-type", b"application/json"))
        await self.upstream(dict(scope, headers=headers), receive_speech, send_pcm)


class LoopbackServer(uvicorn.Server):
    async def startup(self, sockets=None):
        await super().startup(sockets)
        if self.started:
            print(f"READY 127.0.0.1 {sockets[0].getsockname()[1]}", flush=True)


def watch_parent():
    while sys.stdin.buffer.read(1024):
        pass
    os._exit(0)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("model", type=Path)
    args = parser.parse_args()
    token = os.environ.get("MONITORA_TTS_TOKEN", "")
    if len(token) < 32 or not token.isascii() or not token.isprintable() or not args.model.is_dir():
        parser.error("a local model directory and per-process speech token are required")
    if os.environ.get("MONITORA_TTS_PARENT") == "1":
        Thread(target=watch_parent, daemon=True).start()
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        server = LoopbackServer(uvicorn.Config(SpeechService(args.model, token), host="127.0.0.1",
                                 access_log=False, proxy_headers=False, ws="none", log_level="warning"))
        server.run(sockets=[listener])


if __name__ == "__main__":
    main()
