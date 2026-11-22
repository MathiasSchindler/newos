"""Offline single-frame Turbo VAE reference; NumPy is not an NPU runtime dependency."""

import argparse
import hashlib
from importlib import import_module
import json
from pathlib import Path
import struct
import zlib

import numpy as np


MODEL = import_module("fetch-image")


class Decoder:
    def __init__(self, data):
        path = data / "vae.safetensors"
        with path.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != MODEL.VAE_SHA256:
                raise ValueError("VAE did not match the official checkpoint")
            source.seek(0)
            size, = struct.unpack("<Q", source.read(8))
            if not 0 < size < 1048576:
                raise ValueError("Unexpected VAE tensor header")
            self.index = json.loads(source.read(size))
        self.raw = np.memmap(path, mode="r", dtype="<u2", offset=size + 8)
        self.config = json.loads((data / "vae-config.json").read_text(encoding="utf-8"))
        if (self.config["dim_mult"], self.config["num_res_blocks"], self.config["out_channels"],
                self.config["scale_factor_spatial"], self.config["is_residual"], self.config["patch_size"]) != (
                [1, 2, 4, 8, 8], 2, 4, 16, True, None):
            raise ValueError("VAE config is not the supported single-frame Turbo decoder")

    def weight(self, name):
        item = self.index[name]
        first, last = item["data_offsets"]
        if (item["dtype"] != "BF16" or not 0 <= first < last <= self.raw.nbytes
                or first % 2 or last - first != 2 * np.prod(item["shape"])):
            raise ValueError(f"Invalid BF16 VAE tensor: {name}")
        return (self.raw[first // 2:last // 2].astype("uint32") << 16).view("float32").reshape(item["shape"])

    def conv(self, x, stem):
        w = self.weight(stem + ".weight")
        out, channels, kh, kw = w.shape
        if x.ndim != 3 or x.shape[-1] != channels or (kh, kw) not in ((1, 1), (3, 3)):
            raise ValueError(f"Mismatched VAE convolution geometry: {stem}")
        bias = self.weight(stem + ".bias")
        height, width = x.shape[:2]
        filters = w.transpose(2, 3, 1, 0).reshape(kh * kw * channels, out)
        if kh == 1:
            return x @ filters + bias
        padded = np.pad(x, ((1, 1), (1, 1), (0, 0)))
        windows = np.lib.stride_tricks.sliding_window_view(padded, (3, 3), axis=(0, 1)).transpose(0, 1, 3, 4, 2)
        result = np.empty((height, width, out), dtype="float32")
        stripe = max(1, (24 * 1024 * 1024) // (width * kh * kw * channels * 4))
        for i in range(0, height, stripe):
            pixels = np.ascontiguousarray(windows[i:i + stripe]).reshape(-1, kh * kw * channels)
            view = result[i:i + stripe]
            view[...] = (pixels @ filters + bias).reshape(view.shape)
        return result

    def norm(self, x, stem):
        gain = self.weight(stem + ".gamma").reshape(-1)
        if gain.shape != (x.shape[-1],):
            raise ValueError("VAE normalization channel mismatch")
        rms = np.sqrt(np.mean(x * x, axis=-1, keepdims=True))
        floor = 1e-12 / np.sqrt(x.shape[-1])
        return x * (gain / np.maximum(rms, floor))

    def residual(self, x, stem):
        short = self.conv(x, stem + ".conv_shortcut") if stem + ".conv_shortcut.weight" in self.index else x
        x = self.conv(silu(self.norm(x, stem + ".norm1")), stem + ".conv1")
        return short + self.conv(silu(self.norm(x, stem + ".norm2")), stem + ".conv2")

    def attention(self, x, stem):
        channels = x.shape[-1]
        qkv = self.conv(self.norm(x, stem + ".norm"), stem + ".to_qkv").reshape(-1, 3 * channels)
        q, k, v = np.split(qkv, 3, axis=1)
        score = (q @ k.T) * np.float32(channels ** -0.5)
        score -= score.max(axis=1, keepdims=True)
        np.exp(score, out=score)
        score /= score.sum(axis=1, keepdims=True)
        return x + self.conv((score @ v).reshape(x.shape), stem + ".proj")

    def decode(self, latent):
        x = denormalize(latent, self.config)
        x = self.conv(self.conv(x, "post_quant_conv"), "decoder.conv_in")
        x = self.residual(x, "decoder.mid_block.resnets.0")
        x = self.attention(x, "decoder.mid_block.attentions.0")
        x = self.residual(x, "decoder.mid_block.resnets.1")
        for i in range(5):
            origin = x
            stem = f"decoder.up_blocks.{i}"
            for j in range(3):
                x = self.residual(x, f"{stem}.resnets.{j}")
            if i < 4:
                x = self.conv(x.repeat(2, axis=0).repeat(2, axis=1), stem + ".upsampler.resample.1")
                # First frame: the checkpoint's temporal shortcut keeps only its final slot.
                height, width, channels = origin.shape
                out = x.shape[-1]
                frames = 2 if i < 3 else 1
                if (out * frames * 4) % channels:
                    raise ValueError("VAE shortcut geometry mismatch")
                shortcut = origin.repeat(out * frames * 4 // channels, axis=-1).reshape(height, width, out, frames, 2, 2)
                x += shortcut[:, :, :, -1].transpose(0, 3, 1, 4, 2).reshape(x.shape)
            print(f"VAE stage {i + 1}/5: {x.shape[0]}x{x.shape[1]}", flush=True)
        x = self.conv(silu(self.norm(x, "decoder.norm_out")), "decoder.conv_out")
        return rgba(x)


def denormalize(latent, config):
    if latent.shape not in ((16, 16, 64), (32, 32, 64)) or latent.dtype.kind != "f" or not np.isfinite(latent).all():
        raise ValueError("Expected finite 16x16 or 32x32 64-channel latents")
    means = np.asarray(config["latents_mean"], dtype="float32")
    scales = np.asarray(config["latents_std"], dtype="float32")
    return latent.astype("float32") * scales + means


def rgba(x):
    if not np.isfinite(x).all():
        raise ValueError("VAE produced nonfinite pixels")
    return np.rint(np.clip((x + 1) * 127.5, 0, 255)).astype("uint8")


def silu(x):
    return x * (0.5 + 0.5 * np.tanh(0.5 * x))


def png(path, pixels):
    height, width, channels = pixels.shape
    if channels != 4 or pixels.dtype != np.uint8:
        raise ValueError("Expected byte RGBA image")

    def chunk(name, payload):
        return struct.pack(">I", len(payload)) + name + payload + struct.pack(">I", zlib.crc32(name + payload))

    scan = b"".join(b"\0" + row.tobytes() for row in pixels)
    with path.open("xb") as output:
        output.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(scan, 5)) + chunk(b"IEND", b""))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("latent", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--data", type=Path, default=MODEL.SOURCE.DATA)
    args = parser.parse_args()
    png(args.output, Decoder(args.data).decode(np.load(args.latent, allow_pickle=False)))
