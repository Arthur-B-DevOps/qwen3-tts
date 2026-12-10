"""Synthesize one machine-generated WAV and record timings and server memory."""
import argparse
from contextlib import closing
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import platform
import secrets
import subprocess
import sys
from threading import Thread
import time
import wave

import numpy as np
import psutil

TEXT = "Сегодня я сохранила твою заметку и добавила её в дневник."
ROUTE = "/v1/audio/speech"
RATE = 24000
FRAMES_PER_WINDOW = RATE // 200


def measure(port, token, output):
    speech = json.dumps({"input": TEXT, "voice": "F1", "language": "russian", "response_format": "pcm"}).encode()
    headers = {"Content-Type": "application/json", "Authorization": "Bearer " + token}
    with closing(HTTPConnection("127.0.0.1", port, timeout=30)) as connection:
        connection.request("POST", ROUTE, speech, {"Content-Type": "application/json"})
        with connection.getresponse() as denied:
            assert denied.status == 401
            denied.read()
        started = time.perf_counter()
        connection.request("POST", ROUTE, speech, headers)
        with connection.getresponse() as response:
            assert response.status == 200, (response.status, response.read(512))
            assert response.getheader("Content-Type") == "audio/pcm"
            assert response.getheader("X-Sample-Rate") == str(RATE)
            assert response.getheader("X-PCM-Format") == "s16le"
            assert response.getheader("X-Voice") == "F1"
            assert response.getheader("X-Machine-Generated") == "true"
            pcm = bytearray()
            chunks = []
            while block := response.read1(1920):
                chunks.append((len(pcm) // 2, time.perf_counter() - started))
                pcm.extend(block)
    assert chunks and len(pcm) % 2 == 0
    samples = np.frombuffer(pcm, dtype="<i2")
    windows = samples[:len(samples) // FRAMES_PER_WINDOW * FRAMES_PER_WINDOW].reshape(-1, FRAMES_PER_WINDOW)
    audible = np.flatnonzero(np.mean(np.square(windows.astype(np.float64)), axis=1) >= (32768 * .01)**2)
    assert len(audible) > 0
    first_frame = int(audible[0]) * FRAMES_PER_WINDOW
    playback_offset = 0.0
    for offset, arrived in chunks:
        if offset > first_frame:
            break
        playback_offset = max(playback_offset, arrived - offset / RATE)
    with wave.open(str(output / "supertonic-f1-machine-generated.wav"), "wb") as target:
        target.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        target.writeframes(pcm)
    return dict(firstPcmSeconds=chunks[0][1], firstSoundSeconds=playback_offset + first_frame / RATE,
                durationSeconds=len(samples) / RATE, sampleRate=RATE, sourceRate=44100)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("model", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    token = secrets.token_hex(36)
    env = dict(os.environ, MONITORA_TTS_TOKEN=token, MONITORA_TTS_PARENT="1", HF_HUB_OFFLINE="1")
    service = Path(__file__).with_name("supertonic_service.py")
    started = time.perf_counter()
    with (args.output / "server.log").open("wb") as log, subprocess.Popen(
        [sys.executable, "-B", str(service), str(args.model)], env=env, stdin=subprocess.PIPE,
        stdout=subprocess.PIPE, stderr=log,
    ) as child:
        process = psutil.Process(child.pid)
        peak = [0]

        def capture_memory():
            while child.poll() is None:
                try:
                    memory = process.memory_info()
                    peak[0] = max(peak[0], getattr(memory, "peak_wset", memory.rss))
                except psutil.NoSuchProcess:
                    break
                time.sleep(.02)

        sampler = Thread(target=capture_memory, daemon=True)
        sampler.start()
        try:
            line = child.stdout.readline()
            assert line.startswith(b"READY 127.0.0.1 "), line
            port = int(line.split()[-1])
            addresses = [c.laddr for c in process.net_connections("tcp") if c.status == psutil.CONN_LISTEN]
            assert addresses == [("127.0.0.1", port)], addresses
            ready = time.perf_counter() - started
            metrics = measure(port, token, args.output)
            memory = process.memory_info()
            metrics.update(peakResidentBytes=max(peak[0], getattr(memory, "peak_wset", memory.rss)),
                           peakMethod="peak_wset" if sys.platform == "win32" else "sampled rss",
                           readySeconds=ready, python=platform.python_version(), system=platform.platform(),
                           architecture=platform.machine(), bind="127.0.0.1", voice="F1", steps=8,
                           model="Supertone/supertonic-3@3cadd1ee6394adea1bd021217a0e650ede09a323",
                           server="ARahim3/supertonic-server@8707a3ad2c6617823920ba96601680a6bf09069f",
                           machineGenerated=True, text=TEXT)
        finally:
            child.stdin.close()
            child.wait(timeout=10)
        sampler.join()
    (args.output / "measurements.json").write_text(json.dumps(metrics, ensure_ascii=False, indent=2), encoding="utf-8")
    (args.output / "MACHINE-GENERATED.txt").write_text(
        "This audio is machine-generated by Supertonic 3 (F1).\n"
        "Аудио сгенерировано машиной (Supertonic 3, F1).\n"
        "Model license: https://huggingface.co/Supertone/supertonic-3/blob/3cadd1ee6394adea1bd021217a0e650ede09a323/LICENSE\n",
        encoding="utf-8",
    )
    print(json.dumps(metrics, ensure_ascii=True))


if __name__ == "__main__":
    main()
