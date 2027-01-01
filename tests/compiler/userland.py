"""Compare self-hosted macOS programs to the same newos tools built by Clang."""

import argparse
import csv
from pathlib import Path
import random
import statistics
import struct
import subprocess
import sys
import tempfile
import time


CASES = [
    ("awk", ["{print $1}"], b"3 a\n", 0, b"3\n"),
    ("awk", ["{print NF}"], b"3 a\n", 0, b"2\n"),
    ("awk", ["{print $2,$1,NF}"], b"3 a\n4 b\n", 0, b"a 3 2\nb 4 2\n"),
    ("awk", ["{n += $1} END {print n}"], b"3 a\n4 b\n", 0, b"7\n"),
    ("awk", ["-F:", "{print NF,$NF}"], b"a::c\nx:y\n", 0, b"3 c\n2 y\n"),
    ("awk", ["BEGIN {"], b"", 1, b""),
    ("wc", ["-w"], b" hello\tworld\n\nthere", 0, b"3\n"),
    ("grep", ["-F", "none"], b"some\n", 1, b""),
    ("grep", ["-F", "-c", "hit"], b"hit\nother\nlast hit", 0, b"2\n"),
    ("sort", [], b"b\na\na\n", 0, b"a\na\nb\n"),
    ("uniq", ["-c"], b"alpha\nalpha\nbeta", 0, b"2 alpha\n1 beta\n"),
    ("base64", ["-d"], b"YQBi\n", 0, b"a\0b"),
    ("base64", ["-d"], b"!!!!\n", 1, b""),
    ("cut", ["-d", ":", "-f", "2"], b"key:value\n", 0, b"value\n"),
]


def execute(binary, args, **kwargs):
    result = subprocess.run([binary.name, *args], executable=binary, timeout=30,
                            stderr=subprocess.PIPE, **kwargs)
    return result.returncode, result.stdout, result.stderr


def check(programs):
    failures = 0
    for name, args, data, status, expected in CASES:
        results = [execute(root / name, args, input=data, stdout=subprocess.PIPE) for root in programs]
        if results[0] != results[1] or results[0][:2] != (status, expected):
            print(name, args, "expected", status, expected, "got", results, file=sys.stderr)
            failures += 1
    if failures:
        sys.exit(f"{failures} utility comparisons failed")
    print(f"{len(CASES)} matched utility checks (status, stdout, stderr)")


def instructions(binary):
    image = binary.read_bytes()
    magic, cpu, _, kind, count = struct.unpack_from("<5I", image)
    if (magic, cpu, kind) != (0xFEEDFACF, 0x0100000C, 2):
        raise ValueError(f"expected Mach-O arm64 executable: {binary}")
    offset = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", image, offset)
        if cmd == 0x19:
            for i in range(struct.unpack_from("<I", image, offset + 64)[0]):
                pos = offset + 72 + 80 * i
                if image[pos:pos+7] != b"__text\0":
                    continue
                length, start = struct.unpack_from("<QI", image, pos + 40)
                if not length or start + length > len(image):
                    raise ValueError(f"invalid __text in {binary}")
                pushes = pops = loads = cleanups = calls = extensions = 0
                for (word,) in struct.iter_unpack("<I", image[start:start+length]):
                    pushes += word & 0xffffffe0 == 0xf81f0fe0
                    pops += word & 0xffffffe0 == 0xf84107e0
                    loads += word & 0xffc003e0 == 0xf94003e0
                    cleanups += word & 0xffc003ff == 0x910003ff
                    calls += word & 0xfc000000 == 0x94000000
                    extensions += word & 0xfffffc00 in (0x93407c00, 0xd3407c00)
                return len(image), length, length // 4, pushes, pops, loads, cleanups, calls, extensions
        offset += size
    raise ValueError(f"missing __text in {binary}")


def workloads():
    block = b"".join((f"{i*7919%10007:05} key-{i%199:03} " +
                      ("target  " if i % 47 == 0 else "sample  ") +
                      "the quick brown fox jumps over a lazy dog\n").encode() for i in range(10000))
    large = block * 20
    yield "lines", "wc", ["-l"], large
    yield "words", "wc", ["-w"], large
    yield "fixed", "grep", ["-F", "-c", "target"], large
    yield "sort", "sort", [], block * 5
    yield "encode", "base64", [], large
    yield "groups", "uniq", ["-c"], b"".join(line * 6 for line in block.splitlines(keepends=True)) * 3
    yield "hex", "hexdump", ["-C"], block[:131072]
    yield "fields", "awk", ["{n += $1} END {print n}"], block * 5


def benchmark(programs, rounds):
    root = programs[0]
    rng = random.Random(3739)
    with (root / "generated-code.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["case", "tool", "bytes", "round", "ncc_us", "clang_us"])
        for case, name, args, data in workloads():
            paths = [directory / name for directory in programs]
            samples = [[], []]
            reference = None
            with tempfile.TemporaryFile() as source:
                source.write(data)
                for iteration in range(rounds + 1):
                    for index in rng.sample([0, 1], 2):
                        source.seek(0)
                        start = time.perf_counter_ns()
                        rc, output, error = execute(paths[index], args, stdin=source,
                                                    stdout=subprocess.DEVNULL if iteration else subprocess.PIPE)
                        elapsed = (time.perf_counter_ns() - start) / 1000
                        if rc or error:
                            sys.exit(f"{case}: {paths[index]} exited {rc}: {error[:256]!r}")
                        if not iteration:
                            if not output:
                                sys.exit(f"{case}: empty output")
                            if reference is None:
                                reference = output
                            elif output != reference:
                                sys.exit(f"{case}: benchmark outputs differ")
                        else:
                            samples[index].append(elapsed)
                    if iteration:
                        writer.writerow([case, name, len(data), iteration, samples[0][-1], samples[1][-1]])
            a, b = map(statistics.median, samples)
            print(f"{case:10s} ncc {a/1000:8.3f} ms  clang {b/1000:8.3f} ms  {a/b:.2f}x")
    with (root / "instructions.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["tool", "compiler", "file", "text", "instructions", "push", "pop",
                         "ldr_sp", "add_sp", "bl", "extend"])
        for binary in sorted(root.iterdir()):
            if binary.is_symlink() or not binary.is_file() or not binary.stat().st_mode & 0o111:
                continue
            for label, directory in zip(("ncc", "clang"), programs):
                writer.writerow([binary.name, label, *instructions(directory / binary.name)])
    print(f"Timing and instruction CSVs: {root}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("selfhost", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--rounds", type=int, default=7)
    options = parser.parse_args()
    if options.rounds < 1:
        parser.error("--rounds must be positive")
    programs = [options.selfhost.resolve(), options.reference.resolve()]
    check(programs)
    if options.benchmark:
        benchmark(programs, options.rounds)
