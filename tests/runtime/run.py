"""Run the already built probes. Python is never inside a timed interval."""

import argparse
import csv
import json
import os
import platform
import statistics
import subprocess
import tempfile
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
ENGINES = ("native", "hosted", "libc")


def probe(exe, directory, milliseconds, prefix):
    result = subprocess.run(
        [exe, str(milliseconds), prefix], cwd=directory, check=True, timeout=180,
        env=dict(os.environ, LC_ALL="C", TMPDIR=str(directory) + "/"),
        stdout=subprocess.PIPE, text=True,
    )
    rows = {}
    for row in csv.reader(result.stdout.splitlines()):
        name, size, volume, paired, reps, elapsed = row
        key = name, int(size)
        reps, elapsed = int(reps), int(elapsed)
        if (key in rows or not name.startswith(prefix) or paired not in ("0", "1")
                or key[1] < 0 or int(volume) < 0 or reps <= 0
                or (elapsed <= 0 if milliseconds else elapsed != 0)):
            raise ValueError(f"{exe}: invalid measurement {row}")
        rows[key] = int(volume), int(paired), reps, elapsed
    return rows


def validate(batch):
    shapes = {engine: {k: v[:2] for k, v in rows.items()} for engine, rows in batch.items()}
    native = shapes["native"]
    if not native:
        raise ValueError("no cases matched the requested prefix")
    if shapes["libc"] != {k: v for k, v in native.items() if v[1]}:
        raise ValueError("native and libc cases or input sizes differ")
    # POSIX currently has no native worker backend. Never report serial
    # fallback as a four-worker measurement.
    serial = {k: v for k, v in native.items() if not k[0].startswith(("pool.four", "pool.sized"))}
    if shapes["hosted"] not in (native, serial):
        raise ValueError("native and hosted workloads differ")
    return shapes


def report(directory, samples):
    columns = ["case", "size", "bytes_per_op"]
    for engine in ENGINES:
        columns.extend([engine + "_ns", engine + "_mad_pct"])
    columns.extend(["native_MiB_s", "native_over_libc"])
    with (directory / "summary.csv").open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(columns)
        for name, size in samples[0]["native"]:
            key = name, size
            volume = samples[0]["native"][key][0]
            row = [name, size, volume]
            medians = {}
            for engine in ENGINES:
                if key not in samples[0][engine]:
                    row.extend(["", ""])
                    continue
                values = [run[engine][key][3] / run[engine][key][2] for run in samples]
                median = medians[engine] = statistics.median(values)
                mad = statistics.median(abs(x - median) for x in values)
                row.extend([f"{median:.4f}", f"{100 * mad / median:.2f}"])
            native = medians["native"]
            row.append(f"{volume * 1e9 / native / 1048576:.3f}" if volume else "")
            row.append(f"{native / medians['libc']:.4f}" if "libc" in medians else "")
            writer.writerow(row)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for engine in ENGINES:
        parser.add_argument(engine, type=Path)
    parser.add_argument("--check", action="store_true", help="check answers without timing")
    parser.add_argument("--filter", default="", help="case name prefix")
    parser.add_argument("--rounds", default=7, type=int)
    parser.add_argument("--ms", default=3, type=int, help="target batch duration in milliseconds")
    args = parser.parse_args()
    if not 1 <= args.rounds <= 101 or not 1 <= args.ms <= 100:
        parser.error("expected 1..101 rounds and 1..100 milliseconds")
    binaries = {k: getattr(args, k).resolve(strict=True) for k in ENGINES}
    if len(set(binaries.values())) != len(binaries):
        parser.error("provide three distinct executables")
    parent = ROOT / "tests/tmp/runtime"
    parent.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(dir=parent, prefix="run-"))
    samples = []
    initial = None
    stamp = datetime.now(timezone.utc).isoformat()
    for i in range(1 if args.check else args.rounds):
        order = ENGINES[i % 3:] + ENGINES[:i % 3]
        batch = {k: probe(binaries[k], directory, 0 if args.check else args.ms, args.filter)
                 for k in order}
        shapes = validate(batch)
        if initial is not None and shapes != initial:
            raise ValueError("case list changed between rounds")
        if initial is None:
            initial = shapes
            print(", ".join(f"{k}: {len(batch[k])} cases" for k in ENGINES), flush=True)
        samples.append(batch)
    if args.check:
        directory.rmdir()
        print("Runtime checks passed")
        return
    with (directory / "samples.csv").open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(["round", "engine", "case", "size", "bytes_per_op", "paired", "reps", "elapsed_ns"])
        for i, batch in enumerate(samples, 1):
            for engine, rows in batch.items():
                for key, values in rows.items():
                    writer.writerow([i, engine, *key, *values])
    report(directory, samples)
    metadata = {
        "start_utc": stamp, "platform": platform.platform(), "machine": platform.machine(),
        "logical_cpus": os.cpu_count(), "page_bytes": os.sysconf("SC_PAGE_SIZE"),
        "rounds": args.rounds, "target_ms": args.ms, "filter": args.filter,
        "binaries": {k: {"name": path.name, "bytes": path.stat().st_size} for k, path in binaries.items()},
    }
    if (ROOT / ".git").exists():
        metadata["head"] = subprocess.check_output(
            ["git", "--no-pager", "rev-parse", "HEAD"], cwd=ROOT, text=True, timeout=10
        ).strip()
    (directory / "run.json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(f"Runtime results: {directory}")


if __name__ == "__main__":
    main()
