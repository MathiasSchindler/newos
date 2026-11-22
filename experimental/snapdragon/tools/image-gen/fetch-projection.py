"""Fetch one pinned Qwen-Image-2.1-Turbo BF16 matrix, not the full checkpoint."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
from urllib.request import Request, urlopen


REVISION = "fc13ba1986fcb905854dc8de2f52eee395f49b5b"
MODEL = "Qwen/Qwen-Image-2.1-Turbo"
SHARD = "transformer/diffusion_pytorch_model-00001-of-00002.safetensors"
URL = f"https://huggingface.co/{MODEL}/resolve/{REVISION}/{SHARD}"
SHARD_SIZE = 9968332504
SHARD_ETAG = '"0348b3aa6c4c52b90d5c1097014a1dbd35b327e884232a6e96797b63ed2837cd"'
TENSOR = "transformer_blocks.0.attn.to_q.weight"
TENSOR_BYTES = 4096 * 4096 * 2
TENSOR_SHA256 = "34f192410dd361fb958b4d531f225e1489188eac7646aeb6d16c110b3038843d"


def byte_range(start, end):
    request = Request(URL, headers={"Range": f"bytes={start}-{end}"})
    with urlopen(request, timeout=25) as response:
        if (response.status != 206 or response.headers.get("Content-Range") != f"bytes {start}-{end}/{SHARD_SIZE}"
                or response.headers.get("ETag") != SHARD_ETAG):
            raise ValueError("Unexpected HTTP range or shard identity; refusing to read the body")
        data = response.read(end - start + 2)
    if len(data) != end - start + 1:
        raise ValueError("Incomplete or oversized response")
    return data


def fetch(directory):
    directory.mkdir(parents=True, exist_ok=True)
    target = directory / "block0-to-q.bf16"
    receipt = directory / "block0-to-q.json"
    identity = dict(model=MODEL, revision=REVISION, shard=SHARD, tensor=TENSOR, shape=[4096, 4096],
                    dtype="BF16", bytes=TENSOR_BYTES, shard_etag=SHARD_ETAG, sha256=TENSOR_SHA256)
    if target.exists() or receipt.exists():
        data = target.read_bytes()
        if (len(data) != TENSOR_BYTES or hashlib.sha256(data).hexdigest() != TENSOR_SHA256
                or json.loads(receipt.read_text(encoding="utf-8")) != identity):
            raise ValueError("Existing projection or provenance does not match")
        print(f"Reused {target} ({TENSOR_SHA256})")
        return
    header_size, = struct.unpack("<Q", byte_range(0, 7))
    if not 0 < header_size <= 1048576:
        raise ValueError("Unreasonable safetensors header size")
    header = json.loads(byte_range(8, 7 + header_size))
    tensor = header[TENSOR]
    start, end = tensor["data_offsets"]
    if (tensor["dtype"] != "BF16" or tensor["shape"] != identity["shape"] or end - start != TENSOR_BYTES
            or start < 0 or end + header_size + 8 > SHARD_SIZE):
        raise ValueError("Unexpected pinned projection layout")
    data = byte_range(8 + header_size + start, 7 + header_size + end)
    if hashlib.sha256(data).hexdigest() != TENSOR_SHA256:
        raise ValueError("Projection SHA-256 did not match the pinned tensor")
    with target.open("xb") as f:
        f.write(data)
    with receipt.open("x", encoding="utf-8") as f:
        json.dump(identity, f, indent=2)
        f.write("\n")
    print(f"Fetched {target} ({identity['sha256']})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=Path(r"D:\newos-data\image-gen"))
    parser.add_argument("--research-license-accepted", action="store_true",
                        help="Confirm the Qwen Research License for local non-commercial research/evaluation")
    args = parser.parse_args()
    if not args.research_license_accepted:
        parser.error("Review the checkpoint's Qwen Research License and pass --research-license-accepted")
    fetch(args.data)
