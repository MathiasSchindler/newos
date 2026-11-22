"""Drive the native image GUI on an interactive Windows desktop (test-only Python)."""

import argparse
from importlib import import_module
from pathlib import Path
import re
import runpy
import subprocess

import numpy as np


READ_PNG = import_module("test-image").read_png
HARNESS = Path(__file__).resolve().parents[1] / "shared" / "test-translate-gui.py"


def test(gui, reference, capture=None):
    h = runpy.run_path(str(HARNESS))
    h["api"](h["user"], "SetProcessDpiAwarenessContext", h["wt"].BOOL, h["wt"].HANDLE)(-4)
    p = subprocess.Popen([str(gui)], cwd=gui.parent)
    try:
        window = h["wait"](p, lambda: h["find"](p, "NewosImageGen"), 10)

        def text(control):
            return h["text"](h["child"](window, control))

        def click(control):
            assert h["enabled"](h["child"](window, control))
            assert h["post"](window, 0x111, control, 0)

        def status():
            current = text(106)
            if current.startswith(("Cannot", "Could not", "Model assets", "Timed out")):
                raise RuntimeError(f"{current} (run: {text(107)})")
            return current

        h["wait"](p, lambda: "Ready" in status(), 10)
        assert text(102) == "20261122", "Expected the default prepared seed"
        click(103)
        h["wait"](p, lambda: text(107) and (Path(text(107)) / "denoiser.log").is_file(), 20)
        click(104)
        h["wait"](p, lambda: status() == "Cancelled.", 20)
        assert not (Path(text(107)) / "image.png").exists()

        click(103)
        h["wait"](p, lambda: "Step 2/8" in status(), 100)
        if capture:
            h["screenshot"](window, capture.with_name(capture.stem + "-live.png"))
        h["wait"](p, lambda: status().startswith("Done."), 100)
        assert h["enabled"](h["child"](window, 105)), "Save button must be enabled after a successful run"
        if capture:
            h["screenshot"](window, capture)
        run = Path(text(107))
        denoise = (run / "denoiser.log").read_text(errors="replace")
        vae = (run / "vae.log").read_text(errors="replace")
        assert re.findall(r"^Completed NPU step: (\d+)$", denoise, re.M) == list(map(str, range(1, 9)))
        assert "PASS image runner closed" in denoise and "PASS VAE runner closed" in vae
        assert vae.count("PASS native HTP VAE\n") == 2
        expected = READ_PNG(reference)
        initial = READ_PNG(run / "step-1.png")
        assert initial.shape == expected.shape and np.ptp(initial[..., :3]) and np.any(initial != expected)
        np.testing.assert_array_equal(READ_PNG(run / "image.png"), expected)
        assert h["post"](window, 0x10, 0, 0)
        assert p.wait(timeout=15) == 0
        print(f"PASS native GUI: cancellation, live step progression, distinct preview, exact final pixels ({run})")
    finally:
        if p.poll() is None:
            p.kill()
            p.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gui", type=Path)
    parser.add_argument("reference", type=Path, help="Known 256px HTP PNG for the default prepared prompt and seed")
    parser.add_argument("--capture", type=Path, help="Optional final UI screenshot path (also saves a -live screenshot)")
    args = parser.parse_args()
    test(args.gui.resolve(), args.reference, args.capture)
