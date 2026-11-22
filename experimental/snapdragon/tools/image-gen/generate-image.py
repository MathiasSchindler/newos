"""Generate one fixed-grid Turbo image with a saved prompt; includes a CPU reference."""

import argparse
from contextlib import ExitStack, contextmanager
import hashlib
from importlib import import_module
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
from tempfile import TemporaryFile
from threading import Event, Timer
import time

import numpy as np


REF = import_module("block-reference")
VAE = import_module("decode-image")
NATIVE = import_module("run-projection")
NATIVE_VAE = import_module("native-vae")
DATA = REF.SOURCE.DATA
SIGMAS = (1.0, 0.978453, 0.95418, 0.926626, 0.89508, 0.845148, 0.704534, 0.414568, 0.0)
LAYERS = 32
MAX_IMAGES = 16


def partition_identity(part, side, sdk, layers_per_part):
    identity = dict(partition=part, side=side, runtime_sha256=sdk, checkpoint=REF.SOURCE.PROJECTION.REVISION)
    if layers_per_part != 4:
        identity["layers_per_partition"] = layers_per_part
    return identity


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
    output.write(half_bytes(values))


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


def compile_model(data, build, side, runtime, wait_seconds=0, layers_per_part=4, first_eight=False):
    sdk = stage_runtime(build, runtime)
    exe = NATIVE.build_native(build, "image-native", "image_runtime.c",
                              (f"IMAGE_PARTITION_BLOCKS={layers_per_part}",))
    target_rope, text_rope = REF.frequencies(side)
    deadline = time.monotonic() + wait_seconds
    parts = LAYERS // layers_per_part
    selected = 8 // layers_per_part if first_eight else parts
    for part in range(selected):
        directory = build / f"part{part}"
        directory.mkdir(exist_ok=True)
        binary, receipt = directory / "model.qnnctx", directory / "model.json"
        identity = partition_identity(part, side, sdk, layers_per_part)
        if binary.exists() or receipt.exists():
            if json.loads(receipt.read_text(encoding="utf-8")) != dict(identity, sha256=NATIVE.checksum(binary)):
                raise ValueError(f"Invalid cached native context: {binary}")
            continue
        first = part * layers_per_part
        for block in range(first, first + layers_per_part):
            while not (data / f"block{block}-source.json").is_file():
                if time.monotonic() >= deadline:
                    raise FileNotFoundError(f"Official block {block} has not finished staging")
                time.sleep(2)
        log_path = directory / "compile.log"
        with TemporaryFile(dir=data) as pack, log_path.open("xb") as log:
            pack.write(struct.pack("<4sIII", b"QIG1", side * side, part, layers_per_part))
            for table in (*target_rope, *text_rope):
                write_half(pack, table)
            if part == 0:
                write_half(pack, REF.source_loader(data, 0)("img_in", (REF.WIDTH, 64)))
            if part == parts - 1:
                write_half(pack, REF.load_slice(data, "denoiser-output")("proj_out", (64, REF.WIDTH)))
            for norms, weights in layers(data, first, first + layers_per_part):
                for norm in norms:
                    write_half(pack, norm)
                for packed, scales in weights:
                    pack.write(scales.astype("<f4").tobytes())
                    pack.write(packed.tobytes())
            pack.seek(0)
            print(f"Compiling native denoiser and prefix partition {part + 1}/{selected}", flush=True)
            completed = subprocess.run([str(exe), "--compile"], cwd=directory, stdin=pack, stdout=log,
                                       stderr=subprocess.STDOUT, timeout=480)
        if completed.returncode or "PASS image partition compiled" not in log_path.read_text(encoding="utf-8", errors="replace"):
            raise RuntimeError(f"Cannot compile partition {part}; see {log_path}")
        with receipt.open("x", encoding="utf-8") as f:
            json.dump(dict(identity, sha256=NATIVE.checksum(binary)), f, indent=2)
    print(f"PASS {selected} native {layers_per_part}-layer partitions built", flush=True)


def context_digests(build, side, sdk, layers_per_part, groups, preverify):
    digests = bytearray()
    for part in range(groups):
        directory = build / f"part{part}"
        meta = json.loads((directory / "model.json").read_text(encoding="utf-8"))
        digest = meta.get("sha256") if isinstance(meta, dict) else None
        if (not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest)
                or meta != dict(partition_identity(part, side, sdk, layers_per_part), sha256=digest)):
            raise ValueError(f"Partition {part} certificate does not match model, shape or runtime")
        if preverify and NATIVE.checksum(directory / "model.qnnctx") != digest:
            raise ValueError(f"Partition {part} SHA-256 did not match its certificate")
        if not preverify:
            digests.extend(bytes.fromhex(digest))
    return bytes(digests)


def prepare_native(data, prompt, side, build, runtime, layers_per_part, group_limit=None, *, preverify=False):
    timings = {}
    started = time.perf_counter()
    sdk = stage_runtime(build, runtime)
    timings["runtime_staging_verify"] = time.perf_counter() - started
    exe = build / "image-native.exe"
    if not exe.is_file():
        raise FileNotFoundError("Run --compile before native generation")
    started = time.perf_counter()
    groups = LAYERS // layers_per_part if group_limit is None else group_limit
    digests = context_digests(build, side, sdk, layers_per_part, groups, preverify)
    timings["denoiser_context_verify" if preverify else "denoiser_receipts"] = time.perf_counter() - started
    started = time.perf_counter()
    _, _, modulation, final_gain = boundary(data, schedule(data))
    timings["timestep_conditioning"] = time.perf_counter() - started
    started = time.perf_counter()
    prefix, digest = REF.project_prompt(data, prompt)
    timings["prompt_projection"] = time.perf_counter() - started
    return exe, digests + b"".join(half_bytes(value) for value in (prefix, modulation, final_gain)), digest, timings


def half_bytes(values):
    return np.ascontiguousarray(values, dtype="<f2").tobytes()


class NativeSession:
    def __init__(self, stack, command, cwd, log):
        self.log = log
        self.offset = 0
        with log.open("xb") as report:
            self.process = subprocess.Popen([str(arg) for arg in command], cwd=cwd,
                                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=report)
        stack.callback(self.close)

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=15)
        for stream in (self.process.stdout, self.process.stdin):
            try:
                stream.close()
            except BrokenPipeError:
                # A write failure is already reported by the exchange.
                pass

    @contextmanager
    def deadline(self, seconds):
        expired = Event()

        def abort():
            if self.process.poll() is None:
                expired.set()
                self.process.kill()

        timer = Timer(seconds, abort)
        timer.start()
        try:
            yield
        except OSError as error:
            if expired.is_set():
                raise TimeoutError(f"Native request timed out; see {self.log}") from error
            raise RuntimeError(f"Native pipe failed; see {self.log}") from error
        finally:
            timer.cancel()
            timer.join()
        if expired.is_set():
            raise TimeoutError(f"Native request timed out; see {self.log}")

    def request(self, payload, expected, *, eof=False):
        with self.deadline(600):
            self.process.stdin.write(payload)
            self.process.stdin.flush()
            if eof:
                self.process.stdin.close()
            raw = self.process.stdout.read(expected)
        if len(raw) != expected:
            raise RuntimeError(f"Truncated native response; see {self.log}")
        return raw, self.read_log()

    def read_log(self):
        with self.log.open("rb") as source:
            source.seek(self.offset)
            text = source.read().decode("utf-8", errors="replace").replace("\r\n", "\n")
            self.offset = source.tell()
        return text

    def finish(self, marker):
        with self.deadline(60):
            self.process.stdin.close()
            extra = self.process.stdout.read(1)
            code = self.process.wait(timeout=15) if not extra else None
        text = self.log.read_text(encoding="utf-8", errors="replace")
        if extra or code or marker not in text:
            raise RuntimeError(f"Native runner did not shut down cleanly; see {self.log}")
        return text


def denoise_profile(text, partitions):
    steps = re.findall(r"^Completed NPU step: (\d+)$", text, re.M)
    samples = [(int(step), int(group), int(us)) for step, group, us in
               re.findall(r"^Partition step/group/us: (\d+)/(\d+)/(\d+)$", text, re.M)]
    expected = [(step, group) for step in range(1, 9) for group in range(1, partitions + 1)]
    if ("PASS eight NPU steps, 32 image layers\n" not in text or steps != list(map(str, range(1, 9)))
            or [(step, group) for step, group, _ in samples] != expected):
        raise ValueError("Incomplete denoising step or partition profile")
    return [[us for _, _, us in samples[i:i + partitions]] for i in range(0, len(samples), partitions)]


def logical_w8_rate(profile):
    # Four attention projections plus three MLP projections, one byte per weight.
    weight_bytes = LAYERS * REF.WIDTH * (4 * REF.WIDTH + 3 * REF.MLP)
    return weight_bytes / (1e3 * (sum(map(sum, profile)) / len(profile)))


def timings_from_log(text, labels):
    result = {}
    for key, label in labels.items():
        matches = re.findall(r"^" + re.escape(label) + r": (\d+)$", text, re.M)
        if matches:
            result[key] = int(matches[-1]) / 1e6
    return result


def output_paths(output):
    return tuple(output.with_suffix(suffix) for suffix in (".json", ".npy", ".npu.log", ".vae.log"))


def save_image(output, latent, pixels, seed, digest, denoiser, vae, timings, **detail):
    report, latent_file, _, _ = output_paths(output)
    started = time.perf_counter()
    with latent_file.open("xb") as file:
        np.save(file, latent, allow_pickle=False)
    VAE.png(output, pixels)
    timings["output_write"] = time.perf_counter() - started
    with report.open("x", encoding="utf-8") as file:
        json.dump(dict(seed=seed, prompt_sha256=digest, checkpoint=REF.SOURCE.PROJECTION.REVISION,
                       denoiser=denoiser, vae=vae, steps=8, blocks=32,
                       output_sha256=hashlib.sha256(output.read_bytes()).hexdigest(),
                       denoise_seconds=timings["denoise_request"],
                       vae_seconds=timings["vae_request"] + timings["output_write"],
                       timings_seconds=timings, width=pixels.shape[1], height=pixels.shape[0], **detail),
                  file, indent=2)
        file.write("\n")
    print(f"Generated {output}", flush=True)


def request_vae(runner, latent, config, header=b""):
    side = latent.shape[0]
    packed = header + NATIVE_VAE.pack_latent(latent, config)
    raw, text = runner.request(packed, 2 * (side * 16) ** 2 * 4)
    if text.count("PASS native HTP VAE\n") != 1 or text.count("Execute VAE graph: 0\n") != 1:
        raise RuntimeError(f"Incomplete HTP VAE request; see {runner.log}")
    return NATIVE_VAE.unpack_pixels(raw, side), text


def generate_native(args, build, seeds, outputs, vae_build):
    started = time.perf_counter()
    cpu_started = time.process_time()
    vae_verify_seconds = 0
    if vae_build:
        NATIVE_VAE.verify_vae(args.data, vae_build, args.side)
        config = json.loads((args.data / NATIVE_VAE.CONFIG).read_text(encoding="utf-8"))
        vae_verify_seconds = time.perf_counter() - started
    side, layout = args.side, args.layers_per_partition
    exe, conditioning, digest, phases = prepare_native(args.data, args.prompt, side, build, args.runtime, layout,
                                                       preverify=args.stream)
    phases["vae_verify"] = vae_verify_seconds
    count = len(outputs)
    session_path = outputs[0].with_suffix(".session.json")
    denoise_log = outputs[0].with_suffix(".session.npu.log")
    vae_log = outputs[0].with_suffix(".session.vae.log")
    native_header = (struct.pack("<4sI", b"QIR1", side * side) if args.stream
                     else struct.pack("<4sII", b"QIS2", side * side, count))
    vae_header = struct.pack("<4sII", b"QVB1", side, count + int(args.vae_prime))
    image_seconds = []
    mode = ("--stream" if args.stream else "--session-profile" if args.profile_first_step
            else "--session-vae-prime" if args.vae_prime else "--session")
    with ExitStack() as stack:
        def start_vae():
            launch = time.perf_counter()
            runner = NativeSession(stack, (vae_build / NATIVE_VAE.EXE,), vae_build, vae_log)
            phases["vae_launch"] = time.perf_counter() - launch
            return runner

        launch = time.perf_counter()
        denoise = NativeSession(stack, (exe, mode), build, denoise_log)
        phases["denoiser_launch"] = time.perf_counter() - launch
        vae_runner = None
        for i, (seed, output) in enumerate(zip(seeds, outputs, strict=True)):
            image_start = time.perf_counter() if i else started
            timings = {}
            request_start = time.perf_counter()
            noise = np.random.default_rng(seed).standard_normal((side * side, 64), dtype="float32")
            payload = (native_header + conditioning if i == 0 else b"") + half_bytes(noise)
            prefix_log = ""
            if args.vae_prime and i == 0:
                marker, prefix_log = denoise.request(payload, 4)
                if marker != b"STEP":
                    raise RuntimeError(f"Missing denoiser VAE prime handshake; see {denoise_log}")
                prime_start = time.perf_counter()
                vae_runner = start_vae()
                # Release the first denoiser vote, run a real HTP VAE call, then resume the same latent.
                request_vae(vae_runner, np.zeros((side, side, 64), dtype="<f2"), config, vae_header)
                timings["vae_prime_request"] = time.perf_counter() - prime_start
                payload = b"GO!!"
            raw, text = denoise.request(payload, side * side * 64 * 2, eof=args.stream)
            text = prefix_log + text
            timings["denoise_request"] = time.perf_counter() - request_start
            _, _, log, image_vae_log = output_paths(output)
            with log.open("x", encoding="utf-8", newline="\n") as file:
                file.write(text)
            try:
                profile = denoise_profile(text, LAYERS // layout)
            except ValueError as error:
                raise RuntimeError(f"Incomplete denoiser profile; see {log}") from error
            timings.update(timings_from_log(text, {
                "denoiser_device_open": "Denoiser device open us", "denoiser_restore_bind": "Resident load us",
                "denoiser_rpc_arena": "Denoiser RPC arena us", "denoiser_power_setup": "Denoiser power setup us",
                "denoiser_context_read": "Denoiser context read us", "denoiser_qnn_hydrate": "Denoiser QNN hydrate us",
                "denoiser_context_verify": "Denoiser context SHA-256 us",
                "denoiser_context_load_host_cpu": "Denoiser context load host CPU us",
                "denoiser_vae_prime_pause": "Denoiser VAE prime pause us",
                "denoiser_tensor_bind": "Denoiser tensor bind us",
                "denoiser_prefix": "Full 32-layer NPU prefix us", "denoising": "Eight NPU steps us",
                "denoising_host_cpu": "Eight steps host CPU us"}))
            reused = "Reused resident NPU prefix\n" in text
            if reused != (i > 0):
                raise RuntimeError(f"Unexpected resident-prefix state; see {log}")
            latent = np.frombuffer(raw, dtype="<f2").reshape(side, side, 64)
            if not np.isfinite(latent).all():
                raise ValueError(f"Nonfinite final latent; see {log}")
            request_start = time.perf_counter()
            if vae_build:
                header = b""
                if vae_runner is None:
                    vae_runner = start_vae()
                    header = vae_header
                pixels, text = request_vae(vae_runner, latent, config, header)
                with image_vae_log.open("x", encoding="utf-8", newline="\n") as file:
                    file.write(text)
                timings.update(timings_from_log(text, {
                    "vae_device_open": "VAE device open us", "vae_restore_bind": "VAE restore and bind us",
                    "vae_htp": "VAE HTP run us", "vae_host_cpu": "VAE HTP runs host CPU us"}))
            else:
                pixels = VAE.Decoder(args.data).decode(latent)
            timings["vae_request"] = time.perf_counter() - request_start
            save_image(output, latent, pixels, seed, digest, "qnn-htp-w8",
                       "qnn-htp-fp16" if vae_build else "cpu-reference-fp32", timings,
                       vae_verify_seconds=vae_verify_seconds if i == 0 else 0,
                       layers_per_partition=layout, prefix_reused=reused, partition_execution_us=profile,
                       logical_w8_gb_per_second=logical_w8_rate(profile))
            image_seconds.append(time.perf_counter() - image_start)
            print(f"Image {i + 1}/{count}: {image_seconds[-1]:.3f} s ({'warm' if i else 'cold'})", flush=True)
        shutdown = time.perf_counter()
        text = denoise.finish("PASS image runner closed\n")
        phases.update(timings_from_log(text, {"denoiser_teardown": "Denoiser teardown us"}))
        if vae_runner:
            text = vae_runner.finish("PASS VAE runner closed\n")
            phases.update(timings_from_log(text, {"vae_teardown": "VAE teardown us"}))
        phases["shutdown_wall"] = time.perf_counter() - shutdown
    with session_path.open("x", encoding="utf-8") as file:
        json.dump(dict(phases_seconds=phases, images_seconds=image_seconds, vae_prime=args.vae_prime,
                       python_cpu_seconds=time.process_time() - cpu_started,
                       total_seconds=time.perf_counter() - started), file, indent=2)
        file.write("\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=DATA)
    parser.add_argument("--prompt", type=Path)
    parser.add_argument("--output", type=Path, action="append", help="Fresh PNG path; repeat with --seed for a batch")
    parser.add_argument("--side", type=int, choices=(16, 32), default=16, help="Latent side; image is 16 times larger")
    parser.add_argument("--seed", type=int, action="append", help="One seed per output; default 20261122 for one image")
    parser.add_argument("--cpu-reference", action="store_true", help="Set explicitly for CPU inference, not HTP")
    parser.add_argument("--build", type=Path, help="Isolated native context directory")
    parser.add_argument("--runtime", type=Path, default=NATIVE.ROOT / "build")
    parser.add_argument("--vae-build", type=Path, help="Verified HTP VAE context directory; omit for the CPU VAE")
    parser.add_argument("--compile", action="store_true")
    parser.add_argument("--first-eight", action="store_true", help="Compile only the first eight layers for layout benchmarking")
    parser.add_argument("--layers-per-partition", type=int, choices=(4, 8), default=4)
    parser.add_argument("--wait-for-assets", type=int, default=0, help="Maximum seconds to wait for already running downloads")
    parser.add_argument("--stream", action="store_true", help="Prefer lower resident NPU memory over speed")
    parser.add_argument("--profile-first-step", action="store_true", help="Capture QNN events for the first step (resident only)")
    parser.add_argument("--vae-prime", action="store_true", help="Experimentally prime HTP after step one (256px resident VAE)")
    args = parser.parse_args()
    layout = "" if args.layers_per_partition == 4 else "-8layer"
    build = (args.build or args.data / f"image-native-{args.side}{layout}").resolve()
    if args.compile:
        if (args.output or args.seed or args.cpu_reference or args.stream or args.vae_build or args.profile_first_step
                or args.vae_prime
                or not 0 <= args.wait_for_assets <= 1800):
            parser.error("--compile only builds the denoiser; do not pass generation options")
        compile_model(args.data.resolve(), build, args.side, args.runtime.resolve(), args.wait_for_assets,
                      args.layers_per_partition, args.first_eight)
        return
    if args.first_eight:
        parser.error("--first-eight requires --compile")
    if args.profile_first_step and (args.stream or args.cpu_reference):
        parser.error("--profile-first-step requires resident NPU denoising")
    if not args.output or args.wait_for_assets or (args.cpu_reference and (args.stream or args.vae_build)):
        parser.error("Generation requires --output; --stream and --vae-build apply only to native inference")
    seeds = args.seed or [20261122]
    outputs = [output.resolve() for output in args.output]
    if not 1 <= len(outputs) == len(seeds) <= MAX_IMAGES or any(seed < 0 for seed in seeds):
        parser.error(f"Provide one nonnegative seed per output (maximum {MAX_IMAGES})")
    if len(outputs) > 1 and (args.cpu_reference or args.stream or not args.vae_build):
        parser.error("Multiple images require resident denoising and --vae-build")
    if args.vae_prime and (args.side != 16 or args.layers_per_partition != 4 or not args.vae_build
                           or args.stream or args.profile_first_step or len(outputs) == MAX_IMAGES):
        parser.error("--vae-prime requires 256px, four-layer resident denoising, --vae-build, and at most 15 outputs")
    reserved = [p for out in outputs for p in (out, *output_paths(out))]
    if not args.cpu_reference:
        reserved.extend(outputs[0].with_suffix(suffix) for suffix in (".session.json", ".session.npu.log", ".session.vae.log"))
    if (any(out.suffix.lower() != ".png" or not out.parent.is_dir() for out in outputs)
            or len(set(reserved)) != len(reserved) or any(p.exists() for p in reserved)):
        parser.error("Choose distinct fresh .png outputs and basenames")
    vae_build = args.vae_build.resolve() if args.vae_build else None
    if not vae_build and not (args.data / "vae.safetensors").is_file():
        parser.error("Stage the official VAE before starting generation")
    args.prompt = args.prompt or args.data / "official-prompt.npy"
    if not args.cpu_reference:
        generate_native(args, build, seeds, outputs, vae_build)
        return
    started = time.perf_counter()
    latent, digest = denoise_reference(args.data, args.prompt, args.side, seeds[0])
    timings = dict(denoise_request=time.perf_counter() - started)
    started = time.perf_counter()
    pixels = VAE.Decoder(args.data).decode(latent)
    timings["vae_request"] = time.perf_counter() - started
    save_image(outputs[0], latent, pixels, seeds[0], digest, "cpu-reference-w8", "cpu-reference-fp32",
               timings, vae_verify_seconds=0)


if __name__ == "__main__":
    main()
