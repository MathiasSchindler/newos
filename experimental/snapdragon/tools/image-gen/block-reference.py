"""Prepare an independent NumPy oracle and a native block-0 benchmark fixture."""

import argparse
import hashlib
from importlib import import_module
import json
from pathlib import Path
import struct

import numpy as np


WIDTH, HEADS, DEPTH, MLP, PREFIX = 4096, 32, 128, 12288, 32
MATRICES = ("attn.to_q", "attn.to_k", "attn.to_v", "attn.to_out.0",
            "img_mlp.gate_layer", "img_mlp.proj", "img_mlp.out")
SOURCE = import_module("fetch-block")


def f16(x):
    return x.astype("<f2").astype("float32")


def sigmoid(x):
    return 0.5 * (1 + np.tanh(0.5 * x))


def linear(x, w):
    return f16(x @ w.T)


def ln(x):
    centered = x - x.mean(axis=-1, keepdims=True)
    return f16(centered / np.sqrt(np.mean(centered * centered, axis=-1, keepdims=True) + 1e-6))


def rms(x, scale):
    return f16(x / np.sqrt(np.mean(x * x, axis=-1, keepdims=True) + 1e-6) * scale)


def frequencies(side):
    y, x = np.indices((side, side), dtype="float32").reshape(2, -1) - side // 2
    frame = np.full(side * side, PREFIX, dtype="float32")
    target = np.stack((frame, y, x), axis=1)
    text = np.repeat(np.arange(PREFIX, dtype="float32")[:, None], 3, axis=1)

    def tables(pos):
        arguments = np.concatenate(
            [pos[:, i:i + 1] * 10000.0 ** (-np.arange(0, n, 2, dtype="float32") / n)
             for i, n in enumerate((16, 56, 56))], axis=1)
        return f16(np.cos(arguments)), f16(np.sin(arguments))

    return tables(target), tables(text)


def rope(x, cos, sin):
    grid = x.reshape(-1, HEADS, DEPTH).transpose(1, 0, 2)
    real, imaginary = grid[..., ::2], grid[..., 1::2]
    result = np.empty_like(grid)
    result[..., ::2] = real * cos - imaginary * sin
    result[..., 1::2] = imaginary * cos + real * sin
    return f16(result)


def quantize(weight):
    scales = np.abs(weight).max(axis=1) / 127
    scales[scales == 0] = 1
    scaled = weight / scales[:, None]
    packed = (np.sign(scaled) * np.floor(np.abs(scaled) + 0.5)).clip(-127, 127).astype("int8")
    return packed, scales


def load_slice(data, label, pinned=None, size=None):
    raw_path = data / f"{label}-source.bf16"
    identity = json.loads(raw_path.with_suffix(".json").read_text(encoding="utf-8"))
    with raw_path.open("rb") as source:
        digest = hashlib.file_digest(source, "sha256").hexdigest()
    if (identity["revision"] != SOURCE.PROJECTION.REVISION or identity["sha256"] != digest
            or (pinned is not None and digest != pinned) or raw_path.stat().st_size != identity["bytes"]
            or (size is not None and identity["bytes"] != size)):
        raise ValueError("Block source failed revision/size/SHA verification")
    raw = np.memmap(raw_path, dtype="<u2", mode="r")

    def load(key, shape):
        info = identity["tensors"][key + ".weight"]
        start, end = info["data_offsets"]
        if (info["dtype"] != "BF16" or info["shape"] != list(shape) or end - start != 2 * np.prod(shape)
                or start < 0 or end > raw.nbytes or start % 2):
            raise ValueError(f"Unexpected tensor schema: {key}")
        result = (raw[start // 2:end // 2].astype("uint32") << 16).view("float32").reshape(shape)
        if not np.isfinite(result).all():
            raise ValueError(f"Nonfinite checkpoint tensor: {key}")
        return result

    return load


def source_loader(data, block):
    specs = (
        ("block0", SOURCE.SOURCE_SHA256, SOURCE.END),
        ("block1", SOURCE.SECOND_SHA256, SOURCE.SECOND_END - SOURCE.END),
        ("text-projection", SOURCE.TEXT_SHA256, SOURCE.TEXT_END - SOURCE.TEXT_START),
    )
    return load_slice(data, *specs[block])


def timestep_embedding(load, sigmas):
    args = 1000 * np.asarray(sigmas, dtype="float32")[:, None] * 10000.0 ** (-np.arange(128, dtype="float32") / 128)
    temb = np.concatenate((np.cos(args), np.sin(args)), axis=-1).astype("float32")
    for i, dim in ((1, 256), (2, WIDTH)):
        if i == 2:
            temb = f16(temb * sigmoid(temb))
        temb = linear(f16(temb), load(f"time_text_embed.timestep_embedder.linear_{i}", (WIDTH, dim)))
    return f16(temb * sigmoid(temb))


def modulation_params(load, temb):
    params = linear(temb, load("modulation.1", (4 * WIDTH, WIDTH))).reshape(-1, 4, WIDTH)
    params[:, ::2] = f16(1 + params[:, ::2])
    params[:, 1::2] = f16(np.tanh(params[:, 1::2]))
    return params


def conditioning(load, sigmas):
    return modulation_params(load, timestep_embedding(load, sigmas))


def pack_block(load, block):
    stem = f"transformer_blocks.{block}."
    norms = [load(stem + f"attn.norm_{kind}", (DEPTH,)) for kind in ("q", "k")]
    matrices = []
    for name, shape in zip(MATRICES, ((WIDTH, WIDTH),) * 4 + ((MLP, WIDTH), (MLP, WIDTH), (WIDTH, MLP))):
        matrices.append(quantize(load(stem + name, shape)))
    return norms, matrices


def evaluate(image, params, norms, matrix_data, tables, cached=None, causal=False, dequantized=False):
    def project(matrix, x):
        if dequantized:
            return linear(x, matrix_data[matrix])
        packed, scales = matrix_data[matrix]
        return linear(x, packed.astype("float32") * scales[:, None])

    cos, sin = tables
    x = f16(ln(image) * params[0])
    q = rope(rms(project(0, x).reshape(-1, HEADS, DEPTH), norms[0]), cos, sin)
    k = rope(rms(project(1, x).reshape(-1, HEADS, DEPTH), norms[1]), cos, sin)
    v = project(2, x).reshape(-1, HEADS, DEPTH).transpose(1, 0, 2)
    current = k, v
    if cached:
        k = np.concatenate((cached[0], k), axis=1)
        v = np.concatenate((cached[1], v), axis=1)
    heads = np.empty_like(q)
    causal_mask = np.tri(q.shape[1], dtype=bool) if causal else None
    for head in range(HEADS):
        score = f16(f16(q[head] @ k[head].T) * np.float16(DEPTH ** -0.5))
        if causal:
            score[~causal_mask] = -np.inf
        score = np.exp(score - score.max(axis=-1, keepdims=True))
        heads[head] = f16(f16(score / score.sum(axis=-1, keepdims=True)) @ v[head])
    _, ga, sm, gm = params
    h = f16(image + f16(project(3, heads.transpose(1, 0, 2).reshape(-1, WIDTH)) * ga))
    normalized = f16(ln(h) * sm)
    gate = project(4, normalized)
    wide = f16(f16(gate * f16(sigmoid(gate))) * project(5, normalized))
    result = f16(h + f16(project(6, wide) * gm))
    if not np.isfinite(result).all():
        raise ValueError("Nonfinite reference block")
    return result, current


def prepare(data, side, blocks=1, prompt_embeds=None, output_path=None, htp_prefill=False):
    default_name = f"block0-{side}-w8.bin" if blocks == 1 else f"partition-{side}-w8.bin"
    dest = output_path or data / (f"prefill-{side}-w8.bin" if htp_prefill else default_name)
    if dest.exists() or dest.with_suffix(".json").exists():
        raise FileExistsError(f"Choose a fresh fixture directory or reuse {dest}")
    load = source_loader(data, 0)
    rng = np.random.default_rng(20261122)
    latent = f16(rng.standard_normal((side * side, 64), dtype="float32"))
    image = linear(latent, load("img_in", (WIDTH, 64)))
    prompt_sha256 = None
    if prompt_embeds:
        prefix, prompt_sha256 = project_prompt(data, prompt_embeds)
    else:
        prefix = f16(0.2 * rng.standard_normal((PREFIX, WIDTH), dtype="float32"))
    sigmas = [1.0] if blocks == 1 else [1.0, 0.414568]
    params = conditioning(load, [*sigmas, 0.0])
    img_tables, text_tables = frequencies(side)
    images = [image.copy() for _ in sigmas]
    prefix_input = prefix
    weights, caches = [], []
    for layer in range(blocks):
        norms, matrices = pack_block(load if not layer else source_loader(data, layer), layer)
        weights.append((norms, matrices))
        prefix, cache = evaluate(prefix, params[-1], norms, matrices, text_tables, causal=True)
        caches.append(cache)
        for step in range(len(sigmas)):
            images[step], _ = evaluate(images[step], params[step], norms, matrices, img_tables, cached=cache)
        print(f"Reference block {layer} complete for {len(sigmas)} timesteps", flush=True)
    digest = hashlib.sha256()
    with dest.open("xb") as output:
        def write(value):
            view = memoryview(value).cast("B")
            digest.update(view)
            output.write(view)

        def half(value):
            write(np.ascontiguousarray(value, dtype="<f2"))

        if blocks == 1:
            write(struct.pack("<8sII", b"QWBLK001", side * side, PREFIX))
            for value in (*weights[0][0], params[0], *img_tables, image, *caches[0], images[0]):
                half(value)
        else:
            write(struct.pack("<8sII", b"QWBLK003" if htp_prefill else b"QWBLK002", side * side, PREFIX))
            for value in (params[:-1], *img_tables, image, *images):
                half(value)
            if htp_prefill:
                for value in (params[-1], *text_tables, prefix_input):
                    half(value)
        if blocks > 1:
            for layer, (norms, _) in enumerate(weights):
                for value in (*norms, *caches[layer]):
                    half(value)
        for _, matrices in weights:
            for packed, scales in matrices:
                write(scales.astype("<f4"))
                write(packed)
    with dest.with_suffix(".json").open("x", encoding="utf-8") as output:
        json.dump(dict(reference="numpy-packed-w8", revision=SOURCE.PROJECTION.REVISION, source_sha256=SOURCE.SOURCE_SHA256,
                       sha256=digest.hexdigest(), bytes=dest.stat().st_size,
                       rows=side * side, prefix_rows=PREFIX, blocks=blocks, sigmas=sigmas,
                       second_source_sha256=SOURCE.SECOND_SHA256 if blocks > 1 else None,
                       prefix="external-encoder-embeddings" if prompt_embeds else "seeded-synthetic",
                       htp_prefill=htp_prefill,
                       prompt_sha256=prompt_sha256,
                       text_projection_sha256=SOURCE.TEXT_SHA256 if prompt_embeds else None), output, indent=2)
        output.write("\n")
    print(f"Prepared {dest}", flush=True)


def project_prompt(data, file):
    with file.open("rb") as source:
        prefix = np.load(source, allow_pickle=False)
        source.seek(0)
        digest = hashlib.file_digest(source, "sha256").hexdigest()
    if (not isinstance(prefix, np.ndarray) or prefix.shape != (PREFIX, WIDTH) or prefix.dtype.kind != "f"
            or not np.isfinite(prefix).all()):
        raise ValueError("Encoder embeddings must be a NumPy array of exactly 32 finite rows of width 4096")
    text_weights = source_loader(data, 2)
    prefix = rms(f16(prefix), f16(1 + text_weights("txt_in.text_norm", (WIDTH,))))
    prefix = linear(prefix, text_weights("txt_in.in_layer", (WIDTH, WIDTH)))
    prefix = f16(0.5 * prefix * (1 + np.tanh(np.sqrt(2 / np.pi) * (prefix + 0.044715 * prefix ** 3))))
    return linear(prefix, text_weights("txt_in.out_layer", (WIDTH, WIDTH))), digest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", default=SOURCE.DATA, type=Path)
    parser.add_argument("--side", choices=(16, 32), default=32, type=int)
    parser.add_argument("--blocks", choices=(1, 2), default=1, type=int)
    parser.add_argument("--prompt-embeds", type=Path, help="Per-token (32, 4096) .npy output of the official encoder, without padding")
    parser.add_argument("--output", type=Path, help="Alternative .bin fixture path")
    parser.add_argument("--htp-prefill", action="store_true", help="Include inputs for the causal prefix graph")
    options = parser.parse_args()
    if options.prompt_embeds and not options.output:
        parser.error("--prompt-embeds requires --output to keep the synthetic baseline separate")
    if options.htp_prefill and options.blocks != 2:
        parser.error("--htp-prefill requires --blocks 2")
    prepare(options.data, options.side, options.blocks, options.prompt_embeds, options.output, options.htp_prefill)
