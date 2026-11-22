"""Text-only, layer-streamed NumPy reference for the pinned Turbo Qwen3-VL encoder."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from importlib import import_module
import json
from pathlib import Path
import struct
from urllib.request import Request, urlopen

import numpy as np
from jinja2.sandbox import ImmutableSandboxedEnvironment
from tokenizers import Tokenizer


SOURCE = import_module("fetch-block")
BASE = f"https://huggingface.co/{SOURCE.PROJECTION.MODEL}/resolve/{SOURCE.PROJECTION.REVISION}"
URL = BASE + "/text_encoder/model.safetensors"
BYTES = 17534340584
ETAG = '"7ea4519839c2c16e21cb0fe44b45e93ff858bfdf84fdf0e0e99137712534e875"'
PROCESSOR_SHA256 = {
    "tokenizer.json": "be75606093db2094d7cd20f3c2f385c212750648bd6ea4fb2bf507a6a4c55506",
    "chat_template.jinja": "3636d0f0bd6bef02654cdffdc447b79cb2cef8ab02cc75267345946291a489e4",
}
CHUNK = 64 * 1024 * 1024
NS = "model.language_model."
WIDTH, HEAD, HEADS, KV_HEADS, LAYERS = 4096, 128, 32, 8, 36
SYSTEM = "Comprehend and analyze the provided prompt."
DEFAULT_PROMPT = "A red sailboat on a mountain lake at sunrise, two birds above the water, trees reflected below, golden light."


def range_stream(start, stop):
    request = Request(URL, headers={"Range": f"bytes={start}-{stop - 1}"})
    with urlopen(request, timeout=25) as response:
        if (response.status != 206 or response.headers.get("Content-Range") != f"bytes {start}-{stop - 1}/{BYTES}"
                or response.headers.get("ETag") != ETAG):
            raise ValueError("Unexpected text encoder HTTP range or identity")
        remaining = stop - start
        while remaining:
            data = response.read(min(remaining, 4 * 1024 * 1024))
            if not data:
                raise ValueError("Truncated text encoder range")
            remaining -= len(data)
            yield data


def read_range(start, stop):
    return b"".join(range_stream(start, stop))


def metadata():
    size, = struct.unpack("<Q", read_range(0, 8))
    if not 0 < size <= 1024 * 1024:
        raise ValueError("Unexpected text encoder header length")
    header = json.loads(read_range(8, size + 8))
    return size + 8, header


def get_tokenizer(storage):
    directory = storage / "processor"
    directory.mkdir(exist_ok=True)
    for name, digest in PROCESSOR_SHA256.items():
        path = directory / name
        if not path.is_file():
            with urlopen(f"{BASE}/processor/{name}", timeout=25) as response:
                data = response.read(16 * 1024 * 1024 + 1)
            if not data or len(data) > 16 * 1024 * 1024 or hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f"Unexpected official tokenizer file: {name}")
            with path.open("xb") as output:
                output.write(data)
        with path.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != digest:
                raise ValueError(f"Cached official tokenizer asset failed SHA-256: {name}")
    template = ImmutableSandboxedEnvironment(trim_blocks=True, lstrip_blocks=True).from_string(
        (directory / "chat_template.jinja").read_text(encoding="utf-8"))
    return Tokenizer.from_file(str(directory / "tokenizer.json")), template


def bf16(values):
    raw = np.asarray(values, dtype="float32").view("uint32")
    rounded = (raw + np.uint32(0x7fff) + ((raw >> 16) & 1)) & np.uint32(0xffff0000)
    return rounded.view("float32")


def as_float(raw):
    return (np.asarray(raw, dtype="uint32") << 16).view("float32")


def exact_token_ids(tokenizer, chat_template, prompt):
    system = [{"role": "system", "content": [{"type": "text", "text": SYSTEM}]}]
    drop_ids = tokenizer.encode(chat_template.render(messages=system, add_generation_prompt=False),
                                add_special_tokens=False).ids
    template = f"<|im_start|>system\n{SYSTEM}<|im_end|>\n<|im_start|>user\n{prompt}<|im_end|>\n<|im_start|>assistant\n"
    ids = tokenizer.encode(template, add_special_tokens=False).ids
    if not isinstance(drop_ids, list) or not drop_ids or ids[:len(drop_ids)] != drop_ids:
        raise ValueError("Tokenizer chat template does not match the Turbo system prefix")
    return ids, len(drop_ids)


def fetch_layer(storage, layer, header_size, header):
    stem = f"{NS}layers.{layer}."
    tensors = [desc for name, desc in header.items() if name.startswith(stem)]
    if len(tensors) != 11 or any(item["dtype"] != "BF16" for item in tensors):
        raise ValueError(f"Unexpected checkpoint tensor count or dtype at text layer {layer}")
    ranges = sorted(tuple(item["data_offsets"]) for item in tensors)
    if any(left[1] != right[0] for left, right in zip(ranges, ranges[1:])):
        raise ValueError("Text layer is not a contiguous range")
    first, stop = ranges[0][0], ranges[-1][1]
    filename = storage / f"layer-{layer:02d}.bf16"
    receipt = filename.with_suffix(".json")
    info = dict(revision=SOURCE.PROJECTION.REVISION, etag=ETAG, first=first, stop=stop)
    if filename.exists() or receipt.exists():
        with filename.open("rb") as source:
            draft = hashlib.file_digest(source, "sha256").hexdigest()
        if filename.stat().st_size != stop - first or json.loads(receipt.read_text(encoding="utf-8")) != dict(info, sha256=draft):
            raise ValueError(f"Text layer {layer} failed cached integrity verification")
        return filename, first
    pending = filename.with_suffix(".part")
    digest = hashlib.sha256()
    created = False
    try:
        with pending.open("xb") as output:
            created = True
            for offset in range(first, stop, CHUNK):
                for data in range_stream(header_size + offset, header_size + min(offset + CHUNK, stop)):
                    output.write(data)
                    digest.update(data)
        pending.rename(filename)
        with receipt.open("x", encoding="utf-8") as output:
            json.dump(dict(info, sha256=digest.hexdigest()), output)
        print(f"Fetched official text layer {layer}", flush=True)
        return filename, first
    finally:
        if created and pending.exists():
            pending.unlink()


def norm(x, gain):
    normalized = x / np.sqrt(np.mean(x * x, axis=-1, keepdims=True) + 1e-6)
    return bf16(bf16(normalized) * gain)


def decoder_layer(x, layer, file, first, header, cos, sin):
    raw = np.memmap(file, mode="r", dtype="<u2")

    def w(name, shape):
        item = header[f"{NS}layers.{layer}.{name}.weight"]
        start, end = item["data_offsets"]
        if item["dtype"] != "BF16" or item["shape"] != list(shape) or not first <= start < end <= first + raw.nbytes:
            raise ValueError(f"Unexpected text-layer tensor {layer}/{name}")
        return as_float(raw[(start - first) // 2:(end - first) // 2]).reshape(shape)

    def project(activations, name, rows, cols=WIDTH):
        return bf16(activations @ w(name, (rows, cols)).T)

    def rotate(h):
        h = h.transpose(1, 0, 2)
        rotated = np.concatenate((-h[..., HEAD // 2:], h[..., :HEAD // 2]), axis=-1)
        return bf16(bf16(h * cos) + bf16(rotated * sin))

    z = norm(x, w("input_layernorm", (WIDTH,)))
    q = rotate(norm(project(z, "self_attn.q_proj", WIDTH).reshape(-1, HEADS, HEAD), w("self_attn.q_norm", (HEAD,))))
    k = rotate(norm(project(z, "self_attn.k_proj", KV_HEADS * HEAD).reshape(-1, KV_HEADS, HEAD),
                    w("self_attn.k_norm", (HEAD,)))).repeat(HEADS // KV_HEADS, axis=0)
    v = project(z, "self_attn.v_proj", KV_HEADS * HEAD).reshape(-1, KV_HEADS, HEAD).transpose(1, 0, 2)
    v = v.repeat(HEADS // KV_HEADS, axis=0)
    weights = bf16(bf16(q @ k.transpose(0, 2, 1)) * HEAD ** -0.5)
    weights[:, ~np.tri(x.shape[0], dtype=bool)] = -np.inf
    weights = np.exp(weights - weights.max(axis=-1, keepdims=True))
    weights = bf16(weights / weights.sum(axis=-1, keepdims=True))
    attn = bf16(weights @ v).transpose(1, 0, 2).reshape(-1, WIDTH)
    x = bf16(x + project(attn, "self_attn.o_proj", WIDTH))
    z = norm(x, w("post_attention_layernorm", (WIDTH,)))
    gate = project(z, "mlp.gate_proj", WIDTH * 3)
    gate = bf16(gate * (0.5 + 0.5 * np.tanh(0.5 * gate)))
    wide = bf16(gate * project(z, "mlp.up_proj", WIDTH * 3))
    return bf16(x + project(wide, "mlp.down_proj", WIDTH, WIDTH * 3))


def capture(storage, output, prompt, tokens_only):
    storage.mkdir(parents=True, exist_ok=True)
    tokenizer, chat_template = get_tokenizer(storage)
    ids, drop = exact_token_ids(tokenizer, chat_template, prompt)
    print(f"Text tokens: {len(ids)} total; {drop} system; {len(ids) - drop} prefix", flush=True)
    if tokens_only:
        return
    if len(ids) - drop != 32:
        raise ValueError("Choose a prompt yielding exactly 32 encoder rows for the current HTP partition")
    if output.exists() or output.with_suffix(".json").exists():
        raise FileExistsError(f"Choose a fresh output file: {output}")
    header_size, header = metadata()
    embedding = header[NS + "embed_tokens.weight"]
    if embedding["dtype"] != "BF16" or embedding["shape"] != [151936, WIDTH] or any(not 0 <= i < 151936 for i in ids):
        raise ValueError("Unexpected official embedding tensor")
    start = header_size + embedding["data_offsets"][0]
    lookup = {i: as_float(np.frombuffer(read_range(start + i * WIDTH * 2, start + (i + 1) * WIDTH * 2), "<u2"))
              for i in sorted(set(ids))}
    x = np.stack([lookup[i] for i in ids])
    omega = 5_000_000.0 ** (-np.arange(0, HEAD, 2, dtype="float32") / HEAD)
    angles = np.arange(len(ids), dtype="float32")[:, None] * omega
    cos, sin = [bf16(np.concatenate((act(angles), act(angles)), axis=-1)) for act in (np.cos, np.sin)]
    with ThreadPoolExecutor(max_workers=3) as pool:
        pending = {layer: pool.submit(fetch_layer, storage, layer, header_size, header) for layer in range(3)}
        for layer in range(LAYERS):
            file, first = pending.pop(layer).result()
            if layer + 3 < LAYERS:
                pending[layer + 3] = pool.submit(fetch_layer, storage, layer + 3, header_size, header)
            x = decoder_layer(x, layer, file, first, header, cos, sin)
            if not np.isfinite(x).all():
                raise ValueError(f"Nonfinite text layer {layer} result")
            print(f"Encoded official Qwen3-VL text layer {layer + 1}/{LAYERS}", flush=True)
    info = header[NS + "norm.weight"]
    if info["dtype"] != "BF16" or info["shape"] != [WIDTH]:
        raise ValueError("Unexpected official final text norm")
    lo, hi = info["data_offsets"]
    x = norm(x, as_float(np.frombuffer(read_range(header_size + lo, header_size + hi), "<u2")))[drop:]
    if not np.isfinite(x).all():
        raise ValueError("Nonfinite final encoder state")
    with output.open("xb") as file:
        np.save(file, x, allow_pickle=False)
    with output.with_suffix(".json").open("x", encoding="utf-8") as file:
        json.dump(dict(revision=SOURCE.PROJECTION.REVISION, text_encoder_etag=ETAG, input_ids=ids,
                       system_tokens=drop, rows=len(x), reference="independent-numpy-bf16"),
                  file, indent=2)
        file.write("\n")
    print(f"Captured {output}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=SOURCE.DATA)
    parser.add_argument("--prompt", default=DEFAULT_PROMPT)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--tokens-only", action="store_true")
    parser.add_argument("--research-license-accepted", action="store_true")
    args = parser.parse_args()
    if not args.research_license_accepted:
        parser.error("Review the Qwen Research License and pass --research-license-accepted")
    capture(args.data / "official-text", args.output or args.data / "official-prompt.npy", args.prompt, args.tokens_only)
