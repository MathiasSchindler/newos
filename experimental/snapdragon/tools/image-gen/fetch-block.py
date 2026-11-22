"""Fetch bounded official BF16 slices for the image-generation probes."""

import argparse
import hashlib
from importlib import import_module
import json
from pathlib import Path
import struct


PROJECTION = import_module("fetch-projection")
END = 606601728
SOURCE_SHA256 = "e5bd6957baf50ccaf8a6bd1617a4de8df64839fd3854c32cbc8b8d0248757924"
SECOND_END = 1042809856
SECOND_SHA256 = "159472b8ead493bb46952ab801b817cd23ba0b074bf705c02d35a8aec1a4f3e3"
TEXT_START, TEXT_END = 9901190656, 9968307712
TEXT_SHA256 = "74806b304a444b47f0fc28e373a2ce30756c44d24abb0bb044ccce14c0464a05"
DATA = Path(r"D:\newos-data\image-gen")
CHUNK = 32 * 1024 * 1024


def fetch(data, block=0):
    data.mkdir(parents=True, exist_ok=True)
    label = f"block{block}" if block < 2 else "text-projection"
    payload = data / f"{label}-source.bf16"
    receipt = data / f"{label}-source.json"
    first, limit, count, pinned = (
        (0, END, 13, SOURCE_SHA256),
        (END, SECOND_END, 9, SECOND_SHA256),
        (TEXT_START, TEXT_END, 3, TEXT_SHA256),
    )[block]
    if payload.exists() or receipt.exists():
        identity = json.loads(receipt.read_text(encoding="utf-8"))
        with payload.open("rb") as source:
            digest = hashlib.file_digest(source, "sha256").hexdigest()
        if (identity["revision"] != PROJECTION.REVISION or identity["sha256"] != digest or digest != pinned
                or payload.stat().st_size != limit - first):
            raise ValueError("Cached block source failed provenance verification")
        print(f"Reused {payload}")
        return
    size, = struct.unpack("<Q", PROJECTION.byte_range(0, 7))
    if not 0 < size <= 1048576:
        raise ValueError("Invalid checkpoint header size")
    header = json.loads(PROJECTION.byte_range(8, size + 7))
    items = {key: value for key, value in header.items()
             if key != "__metadata__" and first <= value["data_offsets"][0] and value["data_offsets"][1] <= limit}
    cursor = first
    for item in sorted(items.values(), key=lambda entry: entry["data_offsets"][0]):
        start, end = item["data_offsets"]
        if start != cursor or end <= start or item["dtype"] != "BF16":
            raise ValueError("Unexpected layout of pinned BF16 block source")
        cursor = end
    if cursor != limit or len(items) != count:
        raise ValueError("Unexpected number of contiguous Turbo source tensors")
    start, stop = items[PROJECTION.TENSOR]["data_offsets"] if not block else (0, 0)
    query = data / "block0-to-q.bf16"
    reuse = query.read_bytes() if not block and query.is_file() else b""
    if reuse and (len(reuse) != stop - start or hashlib.sha256(reuse).hexdigest() != PROJECTION.TENSOR_SHA256):
        raise ValueError("Cached query matrix did not match its pinned SHA-256")
    temporary = payload.with_suffix(".part")
    created = False
    try:
        with temporary.open("xb") as output:
            created = True
            digest = hashlib.sha256()
            offset = first
            while offset < limit:
                if reuse and offset == start:
                    chunk = reuse
                else:
                    end = min(offset + CHUNK, start if reuse and offset < start else limit)
                    chunk = PROJECTION.byte_range(8 + size + offset, 7 + size + end)
                output.write(chunk)
                digest.update(chunk)
                offset += len(chunk)
                print(f"Block {block} source {offset - first}/{limit - first} bytes", flush=True)
        if digest.hexdigest() != pinned:
            raise ValueError("Official block slice SHA-256 did not match")
        temporary.rename(payload)
        with receipt.open("x", encoding="utf-8") as output:
            if block:
                for item in items.values():
                    item["data_offsets"] = [offset - first for offset in item["data_offsets"]]
            json.dump(dict(model=PROJECTION.MODEL, revision=PROJECTION.REVISION, sha256=digest.hexdigest(),
                           bytes=limit - first, tensors=items), output, indent=2)
            output.write("\n")
    finally:
        if created and temporary.exists():
            temporary.unlink()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=DATA)
    parser.add_argument("--block", type=int, choices=(0, 1), default=0)
    parser.add_argument("--text-projection", action="store_true", help="Fetch only the DiT text input projection, not Qwen3-VL")
    parser.add_argument("--research-license-accepted", action="store_true")
    options = parser.parse_args()
    if not options.research_license_accepted:
        parser.error("Review the Qwen Research License and pass --research-license-accepted")
    if options.text_projection and options.block:
        parser.error("Choose either --block 1 or --text-projection")
    fetch(options.data, 2 if options.text_projection else options.block)
