"""Convert the official CustomVoice 0.6B matrix weights to per-row INT8."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import urllib.request

import numpy as np

REV = "85e237c12c027371202489a0ec509ded67b5e4b5"
REPO = "Qwen/Qwen3-TTS-12Hz-0.6B-CustomVoice"
WEIGHTS = {
    "model.safetensors": "bc3c7e785eb961179c25450d1acff03f839e0002f2f3a5aeb67b5735c0fa2adb",
    "speech_tokenizer/model.safetensors": "836b7b357f5ea43e889936a3709af68dfe3751881acefe4ecf0dbd30ba571258",
}
ASSETS = tuple(WEIGHTS) + (
    "config.json", "generation_config.json", "merges.txt", "preprocessor_config.json",
    "tokenizer_config.json", "vocab.json", "speech_tokenizer/config.json",
    "speech_tokenizer/configuration.json", "speech_tokenizer/preprocessor_config.json",
)

def verify(path, expected):
    with path.open("rb") as file:
        actual = hashlib.file_digest(file, "sha256").hexdigest()
    if actual != expected:
        raise ValueError(f"SHA-256 mismatch: {path.name}")

def download(source):
    from concurrent.futures import ThreadPoolExecutor
    from time import sleep

    def fetch(name):
        target = source / name
        target.parent.mkdir(parents=True, exist_ok=True)
        staging = target.with_suffix(target.suffix + ".part")
        for attempt in range(3):
            try:
                with urllib.request.urlopen(
                    f"https://huggingface.co/{REPO}/resolve/{REV}/{name}", timeout=90
                ) as response, staging.open("wb") as file:
                    shutil.copyfileobj(response, file, 1 << 20)
                if name in WEIGHTS:
                    verify(staging, WEIGHTS[name])
                staging.replace(target)
                print(f"downloaded {name}: {target.stat().st_size:,} bytes", flush=True)
                return
            except OSError:
                if attempt == 2:
                    raise
                sleep(5)
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(fetch, ASSETS))

def pack(source, dest):
    for name, expected in WEIGHTS.items():
        verify(source / name, expected)
    dest.mkdir(parents=True, exist_ok=True)
    for name in ASSETS:
        if name == "model.safetensors":
            continue
        file = dest / name
        file.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / name, file)

    with (source / "model.safetensors").open("rb") as file:
        length = struct.unpack("<Q", file.read(8))[0]
        header = json.loads(file.read(length))
    data_start = 8 + length
    data = np.memmap(source / "model.safetensors", dtype="u1", mode="r", offset=data_start)
    spec = {"__metadata__": {"qwen_research_precision": "signed-row-int8-f32-scale-v1", "source_revision": REV}}
    offset = 0
    for name, item in header.items():
        if name == "__metadata__":
            continue
        start, end = item["data_offsets"]
        shape = item["shape"]
        if name.startswith("talker.") and item["dtype"] == "BF16" and len(shape) == 2:
            count = shape[0] * shape[1]
            spec[name] = dict(dtype="I8", shape=shape, data_offsets=[offset, offset + count])
            offset += count
            scale_name = name + ".q8_scale"
            count = shape[0] * 4
            spec[scale_name] = dict(dtype="F32", shape=[shape[0]], data_offsets=[offset, offset + count])
            offset += count
        else:
            spec[name] = dict(dtype=item["dtype"], shape=shape, data_offsets=[offset, offset + end - start])
            offset += end - start
    json_header = json.dumps(spec, separators=(",", ":")).encode()
    json_header += b" " * (-len(json_header) % 8)
    quantized = 0
    with (dest / "model.safetensors.part").open("wb") as stream:
        stream.write(struct.pack("<Q", len(json_header)))
        stream.write(json_header)
        for name, item in header.items():
            if name == "__metadata__":
                continue
            start, end = item["data_offsets"]
            if spec[name]["dtype"] != "I8":
                stream.write(data[start:end])
                continue
            shape = item["shape"]
            bf16 = data[start:end].view("<u2").reshape(shape)
            scales = np.empty(shape[0], dtype="<f4")
            for row in range(0, shape[0], 2048):
                stop = min(row + 2048, shape[0])
                values = (bf16[row:stop].astype("<u4") << 16).view("<f4")
                maxabs = np.max(np.abs(values), axis=1)
                scale = np.where(maxabs > 0, maxabs / 127, 1).astype("<f4")
                scales[row:stop] = scale
                values /= scale[:, None]
                np.rint(values, out=values)
                np.clip(values, -127, 127, out=values)
                stream.write(values.astype("i1"))
            stream.write(scales)
            quantized += 1
        assert stream.tell() == 8 + len(json_header) + offset
    (dest / "model.safetensors.part").replace(dest / "model.safetensors")
    print(f"Packed {quantized} INT8 matrices. Model directory: {sum(path.stat().st_size for path in dest.rglob('*') if path.is_file()):,} bytes")

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--download", action="store_true")
    args = parser.parse_args()
    if args.download:
        download(args.source)
    pack(args.source, args.dest)

if __name__ == "__main__":
    main()
