"""Build the native 256px viewer and prepare a local prompt; Python is build-time only."""

import argparse
from importlib import import_module
import json
from pathlib import Path
import struct

import numpy as np


IMAGE = import_module("generate-image")
NATIVE = IMAGE.NATIVE
VAE = IMAGE.NATIVE_VAE
DEFAULT_PROMPT = "A red sailboat on a mountain lake at sunrise, two birds above the water, trees reflected below, golden light."


def wide(value, units):
    raw = str(value).encode("utf-16-le")
    if not raw or len(raw) >= 2 * units or "\0" in str(value):
        raise ValueError(f"Prepared path or label must be 1 to {units - 1} UTF-16 units")
    return raw.ljust(2 * units, b"\0")


def prepare(data, build, vae_build, runtime, prompt, label, seed, gui, bundle):
    if build in (gui, runtime, vae_build) or not (build / "part7" / "model.json").is_file():
        raise ValueError("Build the eight four-layer 256px denoiser contexts first")
    if bundle.exists():
        raise FileExistsError(f"Choose a new prompt bundle: {bundle}")
    gui.mkdir(parents=True, exist_ok=True)
    VAE.verify_vae(data, vae_build, 16)
    exe, conditioning, _, _ = IMAGE.prepare_native(data, prompt, 16, build, runtime, 4)
    NATIVE.build_native(build, "image-native", "image_runtime.c")
    NATIVE.build_native(gui, "image-gui", "image_gui.c")
    config = json.loads((data / VAE.CONFIG).read_text(encoding="utf-8"))
    mean = np.asarray(config["latents_mean"], dtype="<f4")
    scale = np.asarray(config["latents_std"], dtype="<f4")
    if (mean.shape != (64,) or scale.shape != (64,) or not np.isfinite(mean).all()
            or not np.isfinite(scale).all() or not np.all(scale > 0)):
        raise ValueError("Invalid VAE normalization in the prepared prompt")
    noise = IMAGE.half_bytes(np.random.default_rng(seed).standard_normal((256, 64), dtype="float32"))
    asset_paths = (exe, *(build / name for name in NATIVE.RUNTIME_FILES),
                   vae_build / VAE.EXE, *(vae_build / name for name in NATIVE.RUNTIME_FILES),
                   vae_build / VAE.CONTEXT)
    digests = b"".join(bytes.fromhex(NATIVE.checksum(path)) for path in asset_paths)
    with bundle.open("xb") as file:
        file.write(struct.pack("<4sI", b"QIP1", seed))
        for field, units in ((build, 1024), (vae_build, 1024), (label, 512)):
            file.write(wide(field, units))
        file.write(digests + mean.tobytes() + scale.tobytes() + conditioning + noise)
    print(f"GUI: {gui / 'image-gui.exe'}\nPrepared prompt: {bundle}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=IMAGE.DATA)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--vae-build", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, default=NATIVE.ROOT / "build")
    parser.add_argument("--prompt", type=Path, help="Already captured (32, 4096) NumPy embedding")
    parser.add_argument("--label", help="Text displayed in the viewer for this embedding")
    parser.add_argument("--seed", type=int, default=20261122)
    parser.add_argument("--gui-dir", type=Path)
    parser.add_argument("--bundle", type=Path, help="Output .qip path (default: default.qip beside image-gui.exe)")
    args = parser.parse_args()
    data = args.data.resolve()
    gui = (args.gui_dir or data / "image-gui").resolve()
    if args.prompt and not args.label:
        parser.error("--prompt also requires its display --label")
    if not 0 <= args.seed <= 0xffffffff:
        parser.error("--seed must be a 32-bit nonnegative integer")
    prepare(data, (args.build or data / "image-native-16").resolve(), args.vae_build.resolve(),
            args.runtime.resolve(), (args.prompt or data / "official-prompt.npy").resolve(),
            args.label or DEFAULT_PROMPT, args.seed, gui, (args.bundle or gui / "default.qip").resolve())
