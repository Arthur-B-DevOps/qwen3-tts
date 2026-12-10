"""Verify loopback streaming and write WAV to disk without audio playback."""
import argparse
from array import array
import hashlib
import http.client
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
import wave

PHRASE = "Сегодня я сохранила твою заметку и добавила её в дневник."
SAMPLE_RATE = 24000
WINDOW = 120

def frame_metrics(port, phrase):
    body = json.dumps(dict(input=phrase, voice="serena", language="russian",
                           model="qwen3-tts-0.6b-customvoice", response_format="pcm"),
                      ensure_ascii=False).encode()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=150)
    start = time.perf_counter()
    chunks = []
    clock = onset = None
    next_play = 0.0
    partial = b""
    try:
        conn.request("POST", "/v1/audio/speech", body=body,
                     headers={"Content-Type": "application/json"})
        response = conn.getresponse()
        if response.status != 200 or response.getheader("Content-Type") != "audio/pcm" or not response.chunked:
            raise RuntimeError(f"PCM stream missing: {response.status} {response.getheaders()}")
        assert response.getheader("X-Sample-Rate") == "24000"
        assert response.getheader("X-PCM-Format") == "s16le"
        while chunk := response.read1(65536):
            arrival = time.perf_counter() - start
            if clock is None:
                clock = arrival
            chunks.append(chunk)
            chunk = partial + chunk
            end = len(chunk) & ~1
            partial = chunk[end:]
            samples = array('h', chunk[:end])
            if sys.byteorder != "little":
                samples.byteswap()
            playback = max(arrival, next_play)
            if onset is None:
                for i in range(0, len(samples) - WINDOW + 1, WINDOW):
                    energy = sum(x*x for x in samples[i:i+WINDOW])
                    if energy >= WINDOW * (32768 * 0.01)**2:
                        onset = playback + i / SAMPLE_RATE
                        break
            next_play = playback + len(samples) / SAMPLE_RATE
    finally:
        conn.close()
    elapsed = time.perf_counter() - start
    pcm = b''.join(chunks)
    assert not partial and clock is not None and onset is not None and len(chunks) >= 2
    dur = len(pcm) / 2 / SAMPLE_RATE
    return pcm, dict(first_pcm_s=clock, first_audio_s=onset, synthesis_s=elapsed,
                     audio_s=dur, rtf=elapsed/dur, reads=len(chunks))

def check_binding(pid, port):
    if os.name == "nt":
        query = (f"Get-NetTCPConnection -State Listen -OwningProcess {pid} -LocalPort {port} | "
                 "ForEach-Object LocalAddress")
        result = subprocess.check_output(["powershell", "-NoProfile", "-Command", query], text=True)
        assert result.strip().splitlines() == ["127.0.0.1"], repr(result)
    try:
        socket.create_connection(("127.0.0.2", port), timeout=1).close()
    except OSError:
        return
    raise AssertionError("accepted non-configured address 127.0.0.2")

def requests_before_synthesis(port):
    for route, headers, status in [
        ("/v1/tts/stream", {"Content-Type": "application/json"}, 404),
        ("/v1/audio/speech", {"Content-Type": "application/json", "Origin": "https://example.invalid"}, 400),
    ]:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        conn.request("POST", route, body=b"{}", headers=headers)
        response = conn.getresponse()
        assert response.status == status, response.status
        response.read()
        conn.close()

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("weights", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--warm", type=int, default=5)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    start = time.perf_counter()
    metrics = []
    with (args.output / "server.log").open("wb") as stderr:
        process = subprocess.Popen([str(args.binary.resolve()), str(args.weights.resolve()), "0"],
                                   stdout=subprocess.PIPE, stderr=stderr, text=True)
        try:
            line = process.stdout.readline()
            assert line.startswith("READY 127.0.0.1 "), line
            ready = time.perf_counter() - start
            port = int(line.split()[2])
            check_binding(process.pid, port)
            requests_before_synthesis(port)
            for index in range(1 + args.warm):
                pcm, values = frame_metrics(port, PHRASE)
                if index == 0:
                    values["first_audio_from_process_s"] = ready + values["first_audio_s"]
                    with wave.open(str(args.output / "serena-ru.wav"), "wb") as file:
                        file.setparams((1, 2, 24000, 0, "NONE", "not compressed"))
                        file.writeframes(pcm)
                metrics.append(values)
                print(json.dumps(values), flush=True)
        finally:
            process.terminate()
            if hasattr(os, "wait4"):
                _, status, usage = os.wait4(process.pid, 0)
                process.returncode = os.waitstatus_to_exitcode(status)
                peak = usage.ru_maxrss
            else:
                process.wait(timeout=15)
                peak = None
    wave_path = args.output / "serena-ru.wav"
    with wave.open(str(wave_path), "rb") as audio:
        assert audio.getnchannels() == 1 and audio.getsampwidth() == 2 and audio.getframerate() == 24000
        assert any(audio.readframes(audio.getnframes()))
    result = dict(phrase=PHRASE, ready_s=ready, peak_rss_bytes=peak, benchmarks=metrics,
                  wav_sha256=hashlib.sha256(wave_path.read_bytes()).hexdigest(),
                  binding="127.0.0.1", format="s16le, mono, 24000 Hz")
    (args.output / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, ensure_ascii=False), flush=True)

if __name__ == "__main__":
    main()
