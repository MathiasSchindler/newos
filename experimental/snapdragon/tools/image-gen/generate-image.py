"""Generate one fixed-grid Turbo image with a saved prompt; includes a CPU reference."""

import argparse
import hashlib
from importlib import import_module
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
from tempfile import TemporaryFile
import time

import numpy as np


REF = import_module("block-reference")
VAE = import_module("decode-image")
NATIVE = import_module("run-projection")
NATIVE_VAE = import_module("native-vae")
DATA = REF.SOURCE.DATA
SIGMAS = (1.0, 0.978453, 0.95418, 0.926626, 0.89508, 0.845148, 0.704534, 0.414568, 0.0)
PARTS, LAYERS_PER_PART = 8, 4


def schedule(data):
    model = json.loads((data / "turbo-config.json").read_text(encoding="utf-8"))
    scheduler = json.loads((data / "scheduler-config.json").read_text(encoding="utf-8"))
    if (model["sample_sigmas"] != list(SIGMAS[:-1]) or scheduler["_class_name"] != "FlowMatchEulerDiscreteScheduler"
            or scheduler["shift"] != 1 or scheduler["shift_terminal"] is not None
            or any(scheduler[key] for key in ("use_dynamic_shifting", "invert_sigmas", "stochastic_sampling",
                                              "use_karras_sigmas", "use_exponential_sigmas", "use_beta_sigmas"))):
        raise ValueError("Unsupported Turbo schedule configuration")
    return np.asarray(SIGMAS, dtype="float32")


def update(latent, prediction, current, following):
    if latent.shape != prediction.shape or not 0 <= following < current <= 1:
        raise ValueError("Invalid Euler schedule or velocity shape")
    result = REF.f16(latent + (following - current) * prediction)
    if not np.isfinite(result).all():
        raise ValueError("Euler update produced nonfinite latent values")
    return result


def layers(data, first=0, end=32):
    for index in range(first, end):
        load = REF.source_loader(data, index) if index < 2 else REF.load_slice(data, f"block{index}")
        norms, packed = REF.pack_block(load, index)
        yield norms, packed


def boundary(data, sigmas):
    load = REF.source_loader(data, 0)
    tail = REF.load_slice(data, "denoiser-output")
    temb = REF.timestep_embedding(load, [*sigmas[:-1], 0.0])
    modulation = REF.modulation_params(load, temb)
    final_gain = REF.f16(1 + REF.linear(temb[:-1], tail("norm_out.linear", (REF.WIDTH, REF.WIDTH))))
    return (load("img_in", (REF.WIDTH, 64)), tail("proj_out", (64, REF.WIDTH)), modulation, final_gain)


def denoise_reference(data, prompt, side, seed):
    sigmas = schedule(data)
    stem, tail, modulation, final_gain = boundary(data, sigmas)
    prefix, prompt_hash = REF.project_prompt(data, prompt)
    target_rope, text_rope = REF.frequencies(side)
    cached = []
    started = time.perf_counter()
    for index, (norms, packed) in enumerate(layers(data)):
        matrix = [np.ascontiguousarray(w.astype("float32") * scales[:, None]) for w, scales in packed]
        prefix, cache = REF.evaluate(prefix, modulation[-1], norms, matrix, text_rope, causal=True, dequantized=True)
        cached.append((norms, packed, cache))
        if (index + 1) % 4 == 0:
            print(f"Reference prefix: {index + 1}/32 layers", flush=True)
    del matrix, packed
    print(f"Reference prefix: {time.perf_counter() - started:.3f} s", flush=True)
    rng = np.random.default_rng(seed)
    latent = REF.f16(rng.standard_normal((side * side, 64), dtype="float32"))
    for iteration, (current, following) in enumerate(zip(sigmas, sigmas[1:])):
        started = time.perf_counter()
        x = REF.linear(latent, stem)
        for norms, weights, cache in cached:
            x, _ = REF.evaluate(x, modulation[iteration], norms, weights, target_rope, cached=cache)
        prediction = REF.linear(REF.f16(REF.ln(x) * final_gain[iteration]), tail)
        latent = update(latent, prediction, current, following)
        print(f"Reference denoise: step {iteration + 1}/8 {time.perf_counter() - started:.3f} s", flush=True)
    return latent.reshape(side, side, 64), prompt_hash


def write_half(output, values):
    output.write(np.ascontiguousarray(values, dtype="<f2").tobytes())


def stage_runtime(build, runtime):
    if build.resolve() == runtime.resolve():
        raise ValueError("Use a separate directory for native model construction")
    build.mkdir(parents=True, exist_ok=True)
    hashes = {}
    for name in NATIVE.RUNTIME_FILES:
        source, destination = runtime / name, build / name
        hashes[name] = NATIVE.checksum(source)
        if not destination.exists():
            shutil.copyfile(source, destination)
        if NATIVE.checksum(destination) != hashes[name]:
            raise ValueError(f"Staged QNN runtime asset mismatch: {name}")
    return hashes


def compile_model(data, build, side, runtime, wait_seconds=0):
    sdk = stage_runtime(build, runtime)
    exe = NATIVE.build_native(build, "image-native", "image_runtime.c")
    target_rope, text_rope = REF.frequencies(side)
    deadline = time.monotonic() + wait_seconds
    for part in range(PARTS):
        directory = build / f"part{part}"
        directory.mkdir(exist_ok=True)
        binary, receipt = directory / "model.qnnctx", directory / "model.json"
        identity = dict(partition=part, side=side, runtime_sha256=sdk, checkpoint=REF.SOURCE.PROJECTION.REVISION)
        if binary.exists() or receipt.exists():
            if json.loads(receipt.read_text(encoding="utf-8")) != dict(identity, sha256=NATIVE.checksum(binary)):
                raise ValueError(f"Invalid cached native context: {binary}")
            continue
        first = part * LAYERS_PER_PART
        for block in range(first, first + LAYERS_PER_PART):
            while not (data / f"block{block}-source.json").is_file():
                if time.monotonic() >= deadline:
                    raise FileNotFoundError(f"Official block {block} has not finished staging")
                time.sleep(2)
        log_path = directory / "compile.log"
        with TemporaryFile(dir=data) as pack, log_path.open("xb") as log:
            pack.write(struct.pack("<4sIII", b"QIG1", side * side, part, LAYERS_PER_PART))
            for table in (*target_rope, *text_rope):
                write_half(pack, table)
            if part == 0:
                write_half(pack, REF.source_loader(data, 0)("img_in", (REF.WIDTH, 64)))
            if part == PARTS - 1:
                write_half(pack, REF.load_slice(data, "denoiser-output")("proj_out", (64, REF.WIDTH)))
            for norms, weights in layers(data, first, first + LAYERS_PER_PART):
                for norm in norms:
                    write_half(pack, norm)
                for packed, scales in weights:
                    pack.write(scales.astype("<f4").tobytes())
                    pack.write(packed.tobytes())
            pack.seek(0)
            print(f"Compiling native denoiser and prefix partition {part + 1}/{PARTS}", flush=True)
            completed = subprocess.run([str(exe), "--compile"], cwd=directory, stdin=pack, stdout=log,
                                       stderr=subprocess.STDOUT, timeout=300)
        if completed.returncode or "PASS image partition compiled" not in log_path.read_text(encoding="utf-8", errors="replace"):
            raise RuntimeError(f"Cannot compile partition {part}; see {log_path}")
        with receipt.open("x", encoding="utf-8") as f:
            json.dump(dict(identity, sha256=NATIVE.checksum(binary)), f, indent=2)
    print("PASS eight native four-layer partitions built", flush=True)


def denoise_native(data, prompt, side, seed, build, runtime, stream, log):
    sigmas = schedule(data)
    sdk = stage_runtime(build, runtime)
    exe = (build / "image-native.exe")
    if not exe.is_file():
        raise FileNotFoundError("Run --compile before native generation")
    for part in range(PARTS):
        directory = build / f"part{part}"
        meta = json.loads((directory / "model.json").read_text(encoding="utf-8"))
        expected = dict(partition=part, side=side, runtime_sha256=sdk, checkpoint=REF.SOURCE.PROJECTION.REVISION,
                        sha256=NATIVE.checksum(directory / "model.qnnctx"))
        if meta != expected:
            raise ValueError(f"Partition {part} certificate does not match model, shape or runtime")
    _, _, modulation, final_gain = boundary(data, sigmas)
    prefix, digest = REF.project_prompt(data, prompt)
    latent = np.random.default_rng(seed).standard_normal((side * side, 64), dtype="float32")
    output = build / "latent.fp16"
    if output.exists():
        raise FileExistsError("Move the earlier native latent before another run")
    with TemporaryFile(dir=data) as pack, log.open("xb") as result:
        pack.write(struct.pack("<4sI", b"QIR1", side * side))
        for array in (prefix, modulation, final_gain, latent):
            write_half(pack, array)
        pack.seek(0)
        completed = subprocess.run([str(exe), "--stream" if stream else "--resident"], cwd=build, stdin=pack,
                                   stdout=result, stderr=subprocess.STDOUT, timeout=600)
    text = log.read_text(encoding="utf-8", errors="replace")
    steps = re.findall(r"^Completed NPU step: (\d+)$", text, re.M)
    if completed.returncode or "PASS eight NPU steps, 32 image layers" not in text or steps != list(map(str, range(1, 9))):
        raise RuntimeError(f"Native denoising failed; see {log}")
    result = np.fromfile(output, dtype="<f2")
    if result.size != side * side * 64 or not np.isfinite(result).all():
        raise RuntimeError("Invalid native final latent")
    print("\n".join(line for line in text.splitlines()
        if line.startswith(("Resident load us:", "Full 32-layer", "Eight NPU", "Eight steps host"))), flush=True)
    return result.reshape(side, side, 64), digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=DATA)
    parser.add_argument("--prompt", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--side", type=int, choices=(16, 32), default=16, help="Latent side; image is 16 times larger")
    parser.add_argument("--seed", type=int, default=20261122)
    parser.add_argument("--cpu-reference", action="store_true", help="Set explicitly for CPU inference, not HTP")
    parser.add_argument("--build", type=Path, help="Isolated native context directory")
    parser.add_argument("--runtime", type=Path, default=NATIVE.ROOT / "build")
    parser.add_argument("--vae-build", type=Path, help="Verified HTP VAE context directory; omit for the CPU VAE")
    parser.add_argument("--compile", action="store_true")
    parser.add_argument("--wait-for-assets", type=int, default=0, help="Maximum seconds to wait for already running downloads")
    parser.add_argument("--stream", action="store_true", help="Prefer lower resident NPU memory over speed")
    args = parser.parse_args()
    build = (args.build or args.data / f"image-native-{args.side}").resolve()
    if args.compile:
        if args.output or args.cpu_reference or args.stream or args.vae_build or not 0 <= args.wait_for_assets <= 1800:
            parser.error("--compile only builds the denoiser; do not pass generation options")
        compile_model(args.data.resolve(), build, args.side, args.runtime.resolve(), args.wait_for_assets)
        return
    if not args.output or args.wait_for_assets or (args.cpu_reference and (args.stream or args.vae_build)):
        parser.error("Generation requires --output; --stream and --vae-build apply only to native inference")
    report = args.output.with_suffix(".json")
    latent_file = args.output.with_suffix(".npy")
    vae_log = args.output.with_suffix(".vae.log")
    if (args.output.suffix.lower() != ".png" or not args.output.parent.is_dir()
            or any(p.exists() for p in (args.output, report, latent_file))
            or (args.vae_build and vae_log.exists())):
        parser.error("Choose a fresh .png output and basename")
    if args.seed < 0:
        parser.error("--seed must be nonnegative")
    vae_build = args.vae_build.resolve() if args.vae_build else None
    started = time.perf_counter()
    if vae_build:
        NATIVE_VAE.verify_vae(args.data, vae_build, args.side)
    elif not (args.data / "vae.safetensors").is_file():
        parser.error("Stage the official VAE before starting generation")
    vae_verify_seconds = time.perf_counter() - started
    started = time.perf_counter()
    prompt = args.prompt or args.data / "official-prompt.npy"
    log = args.output.with_suffix(".npu.log")
    if args.cpu_reference:
        latent, digest = denoise_reference(args.data, prompt, args.side, args.seed)
    else:
        latent, digest = denoise_native(args.data, prompt, args.side, args.seed, build, args.runtime, args.stream, log)
    denoise_seconds = time.perf_counter() - started
    with latent_file.open("xb") as file:
        np.save(file, latent, allow_pickle=False)
    if not args.cpu_reference:
        (build / "latent.fp16").unlink()
    started = time.perf_counter()
    if vae_build:
        pixels = NATIVE_VAE.decode_vae(args.data, vae_build, latent, vae_log)
    else:
        pixels = VAE.Decoder(args.data).decode(latent)
    VAE.png(args.output, pixels)
    vae_seconds = time.perf_counter() - started
    with report.open("x", encoding="utf-8") as file:
        json.dump(dict(seed=args.seed, prompt_sha256=digest, checkpoint=REF.SOURCE.PROJECTION.REVISION,
                       denoiser="cpu-reference-w8" if args.cpu_reference else "qnn-htp-w8",
                       vae="qnn-htp-fp16" if vae_build else "cpu-reference-fp32", steps=8, blocks=32,
                       output_sha256=hashlib.sha256(args.output.read_bytes()).hexdigest(),
                       denoise_seconds=denoise_seconds, vae_seconds=vae_seconds,
                       vae_verify_seconds=vae_verify_seconds,
                       width=pixels.shape[1], height=pixels.shape[0]), file, indent=2)
        file.write("\n")
    print(f"Generated {args.output}", flush=True)


if __name__ == "__main__":
    main()
