"""Stage the remaining official Turbo denoiser and VAE assets by verified ranges."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from importlib import import_module
import json
from pathlib import Path
import struct
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen


SOURCE = import_module("fetch-block")
BASE = f"https://huggingface.co/{SOURCE.PROJECTION.MODEL}/resolve/{SOURCE.PROJECTION.REVISION}"
SECOND = ("transformer/diffusion_pytorch_model-00002-of-00002.safetensors",
          4261951904, "4dc8e7177ce9e4c9bd4904a21421490ed256ffe6641631ad61b932cca6cd56ec")
FIRST = (SOURCE.PROJECTION.SHARD, SOURCE.PROJECTION.SHARD_SIZE, SOURCE.PROJECTION.SHARD_ETAG.strip('"'))
VAE = ("vae/diffusion_pytorch_model.safetensors", 675508656,
       "a11649bc4db21063f7ba464cf5a9c1de992796a45adfabe721bf7aea88c1a087")
VAE_SHA256 = "71879ffd5321e6d10c3c87513e2b474b1252efa7f3dec2969214a9bf06a6dd5c"
CHUNK = 64 * 1024 * 1024


def stream(shard, start, stop):
    name, size, identity = shard
    request = Request(f"{BASE}/{name}", headers={"Range": f"bytes={start}-{stop - 1}"})
    with urlopen(request, timeout=35) as response:
        if (response.status != 206 or response.headers.get("Content-Range") != f"bytes {start}-{stop - 1}/{size}"
                or response.headers.get("ETag") != f'"{identity}"'):
            raise ValueError(f"Unexpected content identity for {name}")
        remaining = stop - start
        while remaining:
            data = response.read(min(4 * 1024 * 1024, remaining))
            if not data:
                raise ValueError(f"Truncated range for {name}")
            remaining -= len(data)
            yield data


def read(shard, start, stop):
    return b"".join(stream(shard, start, stop))


def fetch_chunk(shard, start, stop):
    for attempt in range(3):
        try:
            return read(shard, start, stop)
        except HTTPError as exc:
            if exc.code not in (408, 429, 500, 502, 503, 504) or attempt == 2:
                raise
        except (URLError, TimeoutError):
            if attempt == 2:
                raise
        time.sleep(2 ** attempt)
    raise AssertionError("Unreachable range retry state")


def header(shard):
    size, = struct.unpack("<Q", read(shard, 0, 8))
    if not 0 < size <= 1048576:
        raise ValueError(f"Invalid Safetensors header size in {shard[0]}")
    return size + 8, json.loads(read(shard, 8, size + 8))


def write_ranges(file, shard, start, stop, digest):
    pending = file.with_suffix(".part")
    if not file.exists():
        created = False
        h = hashlib.sha256()
        try:
            with pending.open("xb") as output:
                created = True
                for cursor in range(start, stop, CHUNK):
                    data = fetch_chunk(shard, cursor, min(cursor + CHUNK, stop))
                    output.write(data)
                    h.update(data)
            if digest and h.hexdigest() != digest:
                raise ValueError(f"Incorrect official SHA-256 for {file.name}")
            pending.rename(file)
            return h.hexdigest()
        finally:
            if created and pending.exists():
                pending.unlink()
    if file.stat().st_size != stop - start:
        raise ValueError(f"Unexpected cached size for {file}")
    with file.open("rb") as source:
        result = hashlib.file_digest(source, "sha256").hexdigest()
    if digest and result != digest:
        raise ValueError(f"Incorrect cached SHA-256 for {file}")
    return result


def stage_slice(data, label, selector, indexes, count=9):
    regions, tensors = [], {}
    size = 0
    for shard, base, index in indexes:
        subset = {key: value for key, value in index.items() if selector(key)}
        if not subset:
            continue
        starts = sorted(tuple(item["data_offsets"]) for item in subset.values())
        first, last = starts[0][0], starts[-1][1]
        if (any(a[1] != b[0] for a, b in zip(starts, starts[1:])) or base + last > shard[1]
                or any(item["dtype"] != "BF16" for item in subset.values())):
            raise ValueError(f"Unexpected checkpoint layout for {label}")
        if tensors.keys() & subset.keys():
            raise ValueError(f"Duplicate checkpoint tensors for {label}")
        tensors.update({key: dict(item, data_offsets=[size + n - first for n in item["data_offsets"]])
                        for key, item in subset.items()})
        regions.append((shard, base + first, base + last))
        size += last - first
    if len(tensors) != count:
        raise ValueError(f"Incomplete checkpoint tensor set for {label}: {len(tensors)}")
    payload = data / f"{label}-source.bf16"
    receipt = payload.with_suffix(".json")
    previous = json.loads(receipt.read_text(encoding="utf-8")) if receipt.exists() else None
    identity = dict(model=SOURCE.PROJECTION.MODEL, revision=SOURCE.PROJECTION.REVISION, bytes=size, tensors=tensors)
    if len(regions) == 1:
        shard, first, last = regions[0]
        identity.update(shard=shard[0], etag=shard[2])
    else:
        identity["regions"] = [dict(shard=shard[0], etag=shard[2], first=first, last=last)
                               for shard, first, last in regions]
    if previous and {k: v for k, v in previous.items() if k != "sha256"} != identity:
        raise ValueError(f"Stale checkpoint receipt for {label}")
    if payload.exists() != bool(previous):
        raise ValueError(f"Checkpoint slice or receipt missing for {label}")
    if len(regions) == 1:
        digest = write_ranges(payload, shard, first, last, previous and previous["sha256"])
    elif previous:
        with payload.open("rb") as source:
            digest = hashlib.file_digest(source, "sha256").hexdigest()
        if payload.stat().st_size != size or digest != previous["sha256"]:
            raise ValueError(f"Incorrect cached SHA-256 for {label}")
    else:
        pending = payload.with_suffix(".part")
        hash_state = hashlib.sha256()
        with pending.open("xb") as output:
            try:
                for shard, first, last in regions:
                    for cursor in range(first, last, CHUNK):
                        chunk = fetch_chunk(shard, cursor, min(cursor + CHUNK, last))
                        output.write(chunk)
                        hash_state.update(chunk)
            except (OSError, ValueError):
                output.close()
                pending.unlink()
                raise
        pending.rename(payload)
        digest = hash_state.hexdigest()
    if not previous:
        with receipt.open("x", encoding="utf-8") as output:
            json.dump(dict(identity, sha256=digest), output, indent=2)
            output.write("\n")
    print(f"Ready {label}: {size} bytes", flush=True)


def fetch(data, workers):
    data.mkdir(parents=True, exist_ok=True)
    indexes = [(s, *header(s)) for s in (FIRST, SECOND)]
    with ThreadPoolExecutor(max_workers=workers) as pool:
        jobs = [pool.submit(write_ranges, data / "vae.safetensors", VAE, 0, VAE[1], VAE_SHA256),
                pool.submit(stage_slice, data, "denoiser-output",
                            lambda name: name in ("norm_out.linear.weight", "proj_out.weight"), indexes, 2)]
        jobs += [pool.submit(stage_slice, data, f"block{i}",
                             lambda name, i=i: name.startswith(f"transformer_blocks.{i}."), indexes)
                 for i in range(2, 32)]
        for job in jobs:
            job.result()
    print("PASS all 32 denoiser blocks and the official VAE are staged", flush=True)


def configuration(data):
    for source, name in (("vae/config.json", "vae-config.json"), ("model_index.json", "turbo-config.json"),
                         ("scheduler/scheduler_config.json", "scheduler-config.json")):
        file = data / name
        if file.exists():
            continue
        with urlopen(f"{BASE}/{source}", timeout=25) as response:
            raw = response.read(65537)
        if not 0 < len(raw) <= 65536 or not isinstance(json.loads(raw), dict):
            raise ValueError(f"Invalid official configuration: {source}")
        with file.open("xb") as output:
            output.write(raw)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", default=SOURCE.DATA, type=Path)
    parser.add_argument("--workers", type=int, choices=(1, 2, 3, 4, 5, 6), default=4)
    parser.add_argument("--vae-only", action="store_true", help="Fetch the VAE and configs without denoiser layers")
    parser.add_argument("--block", type=int, choices=range(2, 32), help="Fetch one denoiser layer without the VAE")
    parser.add_argument("--research-license-accepted", action="store_true")
    args = parser.parse_args()
    if not args.research_license_accepted:
        parser.error("Review the Qwen Research License and pass --research-license-accepted")
    args.data.mkdir(parents=True, exist_ok=True)
    configuration(args.data)
    if args.vae_only and args.block is not None:
        parser.error("Choose either --vae-only or --block")
    if args.block is not None:
        indexes = [(shard, *header(shard)) for shard in (FIRST, SECOND)]
        stage_slice(args.data, f"block{args.block}",
                    lambda name: name.startswith(f"transformer_blocks.{args.block}."), indexes)
    elif args.vae_only:
        write_ranges(args.data / "vae.safetensors", VAE, 0, VAE[1], VAE_SHA256)
        print("PASS official VAE staged", flush=True)
    else:
        fetch(args.data, args.workers)
