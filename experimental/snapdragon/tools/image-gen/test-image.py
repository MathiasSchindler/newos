"""Small offline tests and a PNG/latent audit for the complete Turbo path."""

import argparse
from contextlib import ExitStack
import hashlib
from importlib import import_module
import json
from pathlib import Path
import re
from statistics import median
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

import numpy as np


IMAGE = import_module("generate-image")
VAE = import_module("decode-image")
ASSETS = import_module("fetch-image")


def read_png(path):
    raw = path.read_bytes()
    if not raw.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("Not a PNG")
    cursor = 8
    image_data = b""
    width = height = 0
    terminated = False
    while cursor < len(raw):
        size, kind = struct.unpack_from(">I4s", raw, cursor)
        first, end = cursor + 8, cursor + 8 + size
        data = raw[first:end]
        if end + 4 > len(raw) or zlib.crc32(kind + data) != struct.unpack_from(">I", raw, end)[0]:
            raise ValueError("Invalid PNG chunk")
        cursor = end + 4
        if kind == b"IHDR":
            width, height, fields = *struct.unpack_from(">II", data), data[8:]
            if fields != bytes((8, 6, 0, 0, 0)):
                raise ValueError("Expected an 8-bit RGBA PNG")
        elif kind == b"IDAT":
            image_data += data
        elif kind == b"IEND":
            terminated = cursor == len(raw)
            break
    if not terminated or not width or not height:
        raise ValueError("Incomplete PNG")
    rows = np.frombuffer(zlib.decompress(image_data), dtype="uint8").reshape(height, 1 + width * 4)
    if rows[:, 0].any():
        raise ValueError("Unexpected PNG predictor")
    return rows[:, 1:].reshape(height, width, 4)


class ImageTests(unittest.TestCase):
    def test_context_digests_distinguish_resident_and_streaming_checks(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            part = build / "part0"
            part.mkdir()
            binary = part / "model.qnnctx"
            model = part / "model.json"
            payload = b"context file"
            digest = hashlib.sha256(payload)
            model.write_text(json.dumps(dict(IMAGE.partition_identity(0, 16, {}, 4), sha256=digest.hexdigest())))
            self.assertEqual(IMAGE.context_digests(build, 16, {}, 4, 1, False), digest.digest())
            binary.write_bytes(payload)
            self.assertEqual(IMAGE.context_digests(build, 16, {}, 4, 1, True), b"")
            binary.write_bytes(payload + b"x")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                IMAGE.context_digests(build, 16, {}, 4, 1, True)
            with self.assertRaisesRegex(ValueError, "certificate"):
                IMAGE.context_digests(build, 32, {}, 4, 1, False)

    def test_native_session_transfers_two_responses_and_keeps_logs_separate(self):
        child = ("import sys\n"
                 "for i in range(2):\n"
                 " data = sys.stdin.buffer.read(4)\n"
                 " print(f'request {i}', file=sys.stderr, flush=True)\n"
                 " sys.stdout.buffer.write(data[::-1]); sys.stdout.buffer.flush()\n"
                 "assert not sys.stdin.buffer.read(1)\n"
                 "print('closed', file=sys.stderr, flush=True)\n")
        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            cwd = Path(directory)
            runner = IMAGE.NativeSession(stack, (sys.executable, "-c", child), cwd, cwd / "session.log")
            self.assertEqual(runner.request(b"abcd", 4), (b"dcba", "request 0\n"))
            self.assertEqual(runner.request(b"ABCD", 4), (b"DCBA", "request 1\n"))
            runner.finish("closed\n")

    def test_native_session_rejects_truncated_response(self):
        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            cwd = Path(directory)
            child = "import sys; sys.stdin.buffer.read(1); sys.stdout.write('x')"
            runner = IMAGE.NativeSession(stack, (sys.executable, "-c", child), cwd, cwd / "short.log")
            with self.assertRaisesRegex(RuntimeError, "Truncated native response"):
                runner.request(b"!", 2)

    def test_native_session_deadline_terminates_a_blocked_child(self):
        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            cwd = Path(directory)
            child = "import time; time.sleep(10)"
            runner = IMAGE.NativeSession(stack, (sys.executable, "-c", child), cwd, cwd / "deadline.log")
            with self.assertRaisesRegex(TimeoutError, "timed out"):
                with runner.deadline(0.2):
                    runner.process.stdout.read(1)

    def test_euler_feedback_and_validation(self):
        latent = np.ones((2, 64), dtype="float32")
        first = IMAGE.update(latent, 2 * latent, 1, .75)
        second = IMAGE.update(first, 2 * first, .75, .5)
        np.testing.assert_array_equal(second, .25)
        with self.assertRaises(ValueError):
            IMAGE.update(latent, latent, .75, 1)

    def test_convolution_uses_spatial_cross_correlation(self):
        class SmallDecoder(VAE.Decoder):
            def weight(self, name):
                if name.endswith(".weight"):
                    return np.arange(18, dtype="float32").reshape(1, 2, 3, 3)
                return np.array([3], dtype="float32")

        x = np.arange(24, dtype="float32").reshape(3, 4, 2)
        px = np.pad(x, ((1, 1), (1, 1), (0, 0)))
        w = np.arange(18, dtype="float32").reshape(2, 3, 3).transpose(1, 2, 0)
        expected = [[np.sum(px[i:i + 3, j:j + 3] * w) + 3 for j in range(4)] for i in range(3)]
        actual = SmallDecoder.__new__(SmallDecoder).conv(x, "unit")
        np.testing.assert_array_equal(actual[:, :, 0], expected)

    def test_png_round_trip_preserves_rgba(self):
        values = np.arange(48, dtype="uint8").reshape(3, 4, 4)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sample.png"
            VAE.png(path, values)
            np.testing.assert_array_equal(read_png(path), values)

    def test_vae_comparison_rejects_alpha_damage_with_identical_rgb(self):
        expected = np.full((3, 4, 4), 255, dtype="uint8")
        actual = expected.copy()
        actual[0, 0, 3] = 220
        with tempfile.TemporaryDirectory() as directory:
            htp, cpu = Path(directory) / "htp.png", Path(directory) / "cpu.png"
            VAE.png(htp, actual)
            VAE.png(cpu, expected)
            with self.assertRaisesRegex(ValueError, "alpha tolerance"):
                compare_vae(htp, cpu)

    def test_layer_split_across_shards_keeps_all_tensor_offsets(self):
        indexes = [
            (("first", 128, "tag1"), 8, {"a": dict(dtype="BF16", shape=[2], data_offsets=[4, 8])}),
            (("second", 128, "tag2"), 16, {"b": dict(dtype="BF16", shape=[3], data_offsets=[2, 8])}),
        ]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with patch.object(ASSETS, "fetch_chunk", side_effect=[b"abcd", b"uvwxyz"]) as fetch:
                ASSETS.stage_slice(root, "layer", lambda _: True, indexes, 2)
            self.assertEqual(fetch.call_count, 2)
            self.assertEqual((root / "layer-source.bf16").read_bytes(), b"abcduvwxyz")
            record = json.loads((root / "layer-source.json").read_text())
            self.assertEqual(record["tensors"]["b"]["data_offsets"], [4, 10])
            with self.assertRaises(ValueError):
                ASSETS.stage_slice(root, "missing", lambda name: name == "a", indexes, 2)


def audit(path):
    pixels = read_png(path)
    height, width, _ = pixels.shape
    metadata = json.loads(path.with_suffix(".json").read_text(encoding="utf-8"))
    if (metadata["steps"] != 8 or metadata["blocks"] != 32 or metadata["width"] != width
            or metadata["height"] != height or metadata["output_sha256"] != hashlib.sha256(path.read_bytes()).hexdigest()):
        raise ValueError("Image receipt does not match the generated PNG")
    latent = np.load(path.with_suffix(".npy"), allow_pickle=False)
    if (latent.shape != (height // 16, width // 16, 64) or not np.isfinite(latent).all()
            or not np.ptp(pixels[..., :3]) or not np.any(pixels[..., 3])):
        raise ValueError("Degenerate final latent or generated image")
    if metadata["denoiser"] == "qnn-htp-w8":
        log = path.with_suffix(".npu.log").read_text(encoding="utf-8")
        if log.count("Completed NPU step:") != 8 or "PASS eight NPU steps, 32 image layers" not in log:
            raise ValueError("Incomplete NPU evidence")
        if "partition_execution_us" in metadata:
            profile = IMAGE.denoise_profile(log, IMAGE.LAYERS // metadata["layers_per_partition"])
            if (profile != metadata["partition_execution_us"]
                    or ("Reused resident NPU prefix\n" in log) != metadata["prefix_reused"]):
                raise ValueError("Denoiser profile or prefix status does not match the image receipt")
    if metadata["vae"] == "qnn-htp-fp16":
        log = path.with_suffix(".vae.log").read_text(encoding="utf-8")
        if log.count("Execute VAE graph: 0\n") != 1 or "PASS native HTP VAE\n" not in log:
            raise ValueError("Incomplete HTP VAE evidence")
    print(f"PASS generated {width}x{height} RGBA, finite latent, complete sampler evidence and PNG integrity")


def compare_vae(path, reference):
    actual = read_png(path)
    expected = read_png(reference)
    if actual.shape != expected.shape:
        raise ValueError("HTP and CPU reference image sizes differ")
    error = np.abs(actual.astype("float32") - expected.astype("float32"))
    rgb_rmse = np.sqrt(np.mean(error[..., :3] ** 2))
    psnr = 20 * np.log10(255 / float(rgb_rmse)) if rgb_rmse else float("inf")
    alpha_p99 = np.percentile(error[..., 3], 99)
    alpha_max = error[..., 3].max()
    print(f"RGB PSNR: {psnr:.2f} dB; RGBA MAE: {error.mean(axis=(0, 1))}; "
          f"alpha p99/max: {alpha_p99:g}/{alpha_max:g}")
    if psnr < 33 or alpha_p99 > 2 or alpha_max > 8:
        raise ValueError("FP16 HTP VAE exceeded saved-latent RGB or alpha tolerance")


def benchmark_layouts(builds, data, runtime, report):
    side, seed = 16, 20261122
    prompt = data / "official-prompt.npy"
    noise = IMAGE.half_bytes(np.random.default_rng(seed).standard_normal((side * side, 64), dtype="float32"))
    layouts = {}
    for layout, build in zip((4, 8), builds, strict=True):
        exe, conditioning, _, _ = IMAGE.prepare_native(data, prompt, side, build, runtime, layout, 8 // layout)
        layouts[layout] = (exe, struct.pack("<4sI", b"QIR2", side * side) + conditioning + noise)
    samples, activations = {4: [], 8: []}, {}
    for trial, layout in enumerate((4, 8, 8, 4), 1):
        exe, payload = layouts[layout]
        log = report.with_suffix(f".trial{trial}.log")
        with ExitStack() as stack:
            runner = IMAGE.NativeSession(stack, (exe, "--benchmark-first-eight"), exe.parent, log)
            raw, _ = runner.request(payload, 2 * side * side * IMAGE.REF.WIDTH, eof=True)
            text = runner.finish("PASS image runner closed\n")
        timing = [int(value) for value in re.findall(r"^First eight graph execute us: (\d+)$", text, re.M)]
        values = np.frombuffer(raw, dtype="<f2")
        if len(timing) != 8 or not np.isfinite(values).all():
            raise ValueError(f"Incomplete layout benchmark; see {log}")
        if layout in activations and activations[layout] != raw:
            raise ValueError(f"Layout {layout} is not deterministic; see {log}")
        activations[layout] = raw
        samples[layout].append(timing)
    expected, actual = (np.frombuffer(activations[i], dtype="<f2").astype("float32") for i in (4, 8))
    if not np.any(expected) or not np.any(actual):
        raise ValueError("Degenerate first-eight activation")
    delta = actual - expected
    medians = {layout: median(us for trial in trials for us in trial[1:]) for layout, trials in samples.items()}
    record = dict(side=side, seed=seed, median_warm_execute_us=medians, samples_us=samples,
                  exact=activations[4] == activations[8], max_abs=float(np.abs(delta).max()),
                  relative_rmse=float(np.linalg.norm(delta) / np.linalg.norm(expected)))
    with report.open("x", encoding="utf-8") as output:
        json.dump(record, output, indent=2)
        output.write("\n")
    print(f"First eight layers: 2x4 {medians[4] / 1000:.2f} ms; 1x8 {medians[8] / 1000:.2f} ms; "
          f"exact={record['exact']}, relative RMSE={record['relative_rmse']:.6g}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path)
    parser.add_argument("--compare-vae", type=Path, nargs=2, metavar=("HTP_PNG", "CPU_PNG"),
                        help="Compare two decodes of the same latent in 8-bit RGBA")
    parser.add_argument("--benchmark-layouts", type=Path, nargs=2, metavar=("FOUR_LAYER", "EIGHT_LAYER"),
                        help="Benchmark the first eight layers as 2x4 and 1x8 HTP graphs")
    parser.add_argument("--benchmark-report", type=Path)
    parser.add_argument("--data", type=Path, default=IMAGE.DATA)
    parser.add_argument("--runtime", type=Path, default=IMAGE.NATIVE.ROOT / "build")
    args = parser.parse_args()
    if bool(args.benchmark_layouts) != bool(args.benchmark_report):
        parser.error("--benchmark-layouts and --benchmark-report must be used together")
    if args.image:
        audit(args.image)
    if args.compare_vae:
        compare_vae(*args.compare_vae)
    if args.benchmark_layouts:
        report = args.benchmark_report.resolve()
        if report.exists() or any(report.with_suffix(f".trial{i}.log").exists() for i in range(1, 5)):
            parser.error("Choose a fresh benchmark report basename")
        benchmark_layouts([p.resolve() for p in args.benchmark_layouts], args.data, args.runtime, report)
    if not (args.image or args.compare_vae or args.benchmark_layouts):
        unittest.main(argv=[__file__])
