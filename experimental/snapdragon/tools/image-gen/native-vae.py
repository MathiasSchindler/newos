"""Compile or replay the official single-frame Turbo VAE on Snapdragon HTP."""

import argparse
from importlib import import_module
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
from tempfile import TemporaryDirectory, TemporaryFile

import numpy as np


VAE = import_module("decode-image")
NATIVE = import_module("run-projection")
CONTEXT = "vae.qnnctx"
RECEIPT = "vae.json"
EXE = "image-vae.exe"
CONFIG = "vae-config.json"


def write_weights(pack, decoder, side):
    pack.write(struct.pack("<4sII", b"QVP1", side, 0))

    def half(value):
        pack.write(np.ascontiguousarray(value, dtype="<f2").tobytes())

    def conv(stem, splits=1):
        w = decoder.weight(stem + ".weight")
        b = decoder.weight(stem + ".bias")
        for weight, bias in zip(np.split(w, splits), np.split(b, splits)):
            half(weight.transpose(2, 3, 1, 0))
            half(bias)

    def norm(stem):
        half(decoder.weight(stem + ".gamma").reshape(-1))

    def residual(stem):
        if stem + ".conv_shortcut.weight" in decoder.index:
            conv(stem + ".conv_shortcut")
        for i in (1, 2):
            norm(f"{stem}.norm{i}")
            conv(f"{stem}.conv{i}")

    conv("post_quant_conv")
    conv("decoder.conv_in")
    residual("decoder.mid_block.resnets.0")
    attn = "decoder.mid_block.attentions.0"
    norm(attn + ".norm")
    conv(attn + ".to_qkv", splits=3)
    conv(attn + ".proj")
    residual("decoder.mid_block.resnets.1")
    for i in range(5):
        stem = f"decoder.up_blocks.{i}"
        for j in range(3):
            residual(f"{stem}.resnets.{j}")
        if i < 4:
            conv(stem + ".upsampler.resample.1")
    norm("decoder.norm_out")
    conv("decoder.conv_out")


def identity(data, build, side):
    return dict(side=side, checkpoint=VAE.MODEL.SOURCE.PROJECTION.REVISION,
                weights_sha256=VAE.MODEL.VAE_SHA256, config_sha256=NATIVE.checksum(data / CONFIG),
                runtime_sha256={name: NATIVE.checksum(build / name) for name in NATIVE.RUNTIME_FILES},
                executable_sha256=NATIVE.checksum(build / EXE),
                context_sha256=NATIVE.checksum(build / CONTEXT))


def compile_vae(data, build, side, runtime):
    if build.exists():
        raise FileExistsError(f"Choose a fresh VAE build directory: {build}")
    decoder = VAE.Decoder(data)
    build.mkdir(parents=True)
    log = build / "compile.log"
    with TemporaryDirectory(dir=build) as scratch:
        stage = Path(scratch)
        for name in NATIVE.RUNTIME_FILES:
            shutil.copyfile(runtime / name, stage / name)
        exe = NATIVE.build_native(stage, "image-vae", "vae_runtime.c")
        with TemporaryFile(dir=build) as pack, log.open("xb") as report:
            write_weights(pack, decoder, side)
            pack.seek(0)
            result = subprocess.run([str(exe)], cwd=stage, stdin=pack, stdout=subprocess.DEVNULL, stderr=report,
                                    timeout=300)
        if result.returncode or "PASS compiled VAE context" not in log.read_text(encoding="utf-8", errors="replace"):
            raise RuntimeError(f"Failed to compile the HTP VAE; see {log}")
        manifest = identity(data, stage, side)
        for name in (*NATIVE.RUNTIME_FILES, EXE, CONTEXT):
            (stage / name).rename(build / name)
    with (build / RECEIPT).open("x", encoding="utf-8") as out:
        json.dump(manifest, out, indent=2)
        out.write("\n")
    print(f"Compiled {side * 16}x{side * 16} HTP VAE in {build}", flush=True)


def verify_vae(data, build, side):
    expected = json.loads((build / RECEIPT).read_text(encoding="utf-8"))
    if expected != identity(data, build, side):
        raise ValueError("VAE context, config, executable or runtime did not match its receipt")


def pack_latent(latent, config):
    x = VAE.denormalize(latent, config).astype("<f2")
    if not np.isfinite(x).all():
        raise ValueError("Invalid FP16 VAE input")
    return x.tobytes()


def unpack_pixels(raw, side):
    if len(raw) != 2 * (side * 16) ** 2 * 4:
        raise ValueError("Unexpected HTP VAE pixel payload size")
    shape = (side * 16, side * 16, 4)
    return VAE.rgba(np.frombuffer(raw, dtype="<f2").reshape(shape).astype("float32"))


def decode_vae(data, build, latent, log, runs=1):
    config = json.loads((data / CONFIG).read_text(encoding="utf-8"))
    if not 1 <= runs <= 9:
        raise ValueError("Invalid FP16 VAE input or run count")
    payload = pack_latent(latent, config)
    side = latent.shape[0]
    with TemporaryFile() as pack, TemporaryFile() as output, log.open("xb") as report:
        pack.write(struct.pack("<4sII", b"QVR1", side, runs))
        pack.write(payload)
        pack.seek(0)
        result = subprocess.run([str(build / EXE)], cwd=build, stdin=pack, stdout=output, stderr=report, timeout=180)
        output.seek(0)
        # Read at most one extra byte so a truncated or oversized response fails.
        raw = output.read(2 * (side * 16) ** 2 * 4 + 1)
    text = log.read_text(encoding="utf-8", errors="replace")
    times = re.findall(r"^VAE HTP run us: (\d+)$", text, re.M)
    if result.returncode or "PASS native HTP VAE" not in text or len(times) != runs:
        raise RuntimeError(f"HTP VAE inference failed; see {log}")
    return unpack_pixels(raw, side)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=VAE.MODEL.SOURCE.DATA)
    parser.add_argument("--runtime", type=Path, default=NATIVE.ROOT / "build")
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--side", type=int, choices=(16, 32), default=16)
    parser.add_argument("--compile", action="store_true")
    parser.add_argument("--latent", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--runs", type=int, choices=range(1, 10), default=1)
    args = parser.parse_args()
    build, data = args.build.resolve(), args.data.resolve()
    if args.compile:
        if args.latent or args.output or args.runs != 1:
            parser.error("--compile does not take a latent, output, or run count")
        compile_vae(data, build, args.side, args.runtime.resolve())
    else:
        if not args.latent or not args.output or args.output.exists():
            parser.error("Replay requires --latent and a fresh --output")
        verify_vae(data, build, args.side)
        latent = np.load(args.latent, allow_pickle=False)
        if latent.shape != (args.side, args.side, 64):
            parser.error("Latent shape does not match --side")
        VAE.png(args.output, decode_vae(data, build, latent, args.output.with_suffix(".vae.log"), args.runs))
