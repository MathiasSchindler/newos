"""Paired warm compiler timings. Run from the project root; stdout is CSV."""

import argparse
import csv
import random
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path


FLAGS = ["--strict-integrated", "--time", "-ffreestanding", "-Isrc/shared", "-Isrc/compiler"]
STAGES = ("preprocess_us", "parse_us", "optimize_us", "output_us", "total_us")
TOOLS = "true echo base64 sort bc grep awk uniq wc cat head tail cut hexdump tr rev".split()


def workloads(root):
    tools = [Path("src/tools") / (name + ".c") for name in TOOLS]
    for source in tools[:7] + [Path("src/compiler/ir.c"), Path("src/compiler/backend_codegen.c")]:
        for mode in ("-fsyntax-only", "-S", "-c"):
            yield source.stem, mode, [source]
    for count in (50, 100, 200, 400, 800):
        source = root / f"functions{count}.c"
        source.write_text("".join(f"int f{i}(int a){{if(a<{i})return a+1;return a-1;}}\n"
                                  for i in range(count)))
        yield source.stem, "-c", [source]
    for count in (0, 100, 300, 700):
        source = root / f"prototypes{count}.c"
        source.write_text("".join(f"int unused{i}(int);\n" for i in range(count)) +
                          (root / "functions100.c").read_text())
        yield source.stem, "-c", [source]
    for count in (50, 200, 400):
        source = root / f"locals{count}.c"
        source.write_text("int f(int a){int s=0;\n" +
                          "".join(f"int v{i}=a+{i};\n" for i in range(count)) +
                          "".join(f"s+=v{i};\n" for i in range(count)) + "return s;}\n")
        yield source.stem, "-c", [source]
    yield "tools16", "separate", tools
    yield "tools16", "manifest", tools


def measure(cc, mode, sources, root):
    outputs = [root / f"{i}.out" for i in range(len(sources))] if mode != "-fsyntax-only" else []
    for path in outputs:
        path.unlink(missing_ok=True)
    if mode == "manifest":
        manifest = root / "inputs.lst"
        manifest.write_text("".join(f"{src}\t{out}\n" for src, out in zip(sources, outputs)))
        commands = [[cc, *FLAGS, "--compile-manifest", manifest]]
    elif outputs:
        flag = "-c" if mode == "separate" else mode
        commands = [[cc, *FLAGS, flag, src, "-o", out] for src, out in zip(sources, outputs)]
    else:
        commands = [[cc, *FLAGS, mode, sources[0]]]
    start = time.perf_counter_ns()
    reports = []
    for command in commands:
        result = subprocess.run(command, stderr=subprocess.PIPE, text=True, timeout=120)
        if result.returncode:
            sys.exit(f"{command}: {result.stderr}")
        reports.extend(result.stderr.splitlines())
    wall = (time.perf_counter_ns() - start) / 1000
    times = [dict(re.findall(r"(\w+_us)=(\d+)", row)) for row in reports if row.startswith("ncc time ")]
    if len(times) != len(sources) or any(not path.stat().st_size for path in outputs):
        raise RuntimeError(f"missing timing or output: {reports}")
    return [wall, *(sum(int(t[key]) for t in times) for key in STAGES)], outputs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--rounds", type=int, default=7)
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    writer = csv.writer(sys.stdout)
    writer.writerow(["case", "mode", "compiler", "round", "wall_us", *STAGES])
    rng = random.Random(2530)
    compilers = [("before", args.before.resolve()), ("after", args.after.resolve())]
    reference = {}
    Path("tests/tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir="tests/tmp") as tmp:
        root = Path(tmp)
        cases = list(workloads(root))
        for iteration in range(args.rounds + 1):
            rng.shuffle(cases)
            for name, mode, sources in cases:
                rng.shuffle(compilers)
                for version, cc in compilers:
                    times, outputs = measure(cc, mode, sources, root)
                    if name.startswith("prototypes") or name == "tools16":
                        key = (version, "tools" if name == "tools16" else "prototypes")
                        data = [path.read_bytes() for path in outputs]
                        if reference.setdefault(key, data) != data:
                            raise RuntimeError(f"{version}: inconsistent output for {name} {mode}")
                    if iteration:
                        writer.writerow([name, mode, version, iteration, *times])


if __name__ == "__main__":
    main()
