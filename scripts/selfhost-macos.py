"""Bootstrap ncc on Darwin, check the compiler fixed point and build the Mac tools."""

import argparse
from pathlib import Path
import struct
import subprocess
import sys


FLAGS = [
    "--target", "macos-aarch64", "--strict-integrated", "--toolchain-report",
    "-ffreestanding", "-DNEWOS_MACOS_NEWLINKER", "-DCOMPILER_LINKER_ENABLE_REPORTING=0",
    "-DNEWOS_RUNTIME_THREAD_SAFE_ALLOC=1", "-DNEWOS_RUNTIME_ALLOC_LOCK=3",
    "-DNEWOS_TOOL_DEFAULT_COLOR_NEVER=1", "-DNEWOS_CRYPTO_CURVE25519_FORCE_64BIT=1",
    "-Isrc/shared", "-Isrc/compiler", "-Isrc/platform/macos", "-Isrc/arch/aarch64/macos",
]
START = "src/platform/macos/newlinker_start.S"
HTTP = "src/shared/tool_http.c"
TLS = "src/platform/macos/tls.c"


def ncc(compiler, *args):
    result = subprocess.run([compiler, *FLAGS, *args], capture_output=True, text=True, timeout=300)
    if result.returncode or result.stderr.strip() != "ncc external_assemblies=0 external_links=0":
        sys.exit(f"{compiler} {args[-1]} (exit {result.returncode}): {result.stderr}")


def objects(compiler, directory, sources, adapters):
    directory.mkdir(parents=True, exist_ok=True)
    result = dict(adapters)
    manifest = directory / "sources.lst"
    with manifest.open("w") as stream:
        for source in sorted(sources - adapters.keys()):
            obj = directory / (source.replace("/", "_") + ".o")
            stream.write(f"{source}\t{obj}\n")
            result[source] = obj
    ncc(compiler, "--compile-manifest", manifest)
    return result


def link(compiler, output, inputs):
    ncc(compiler, "-nostdlib", "-Wl,--macho-compact", *inputs, "-o", output)
    image = output.read_bytes()
    magic, cpu, _, kind, count, length = struct.unpack_from("<6I", image)
    if (magic, cpu, kind) != (0xFEEDFACF, 0x0100000C, 2):
        sys.exit(f"{output}: not a Mach-O arm64 executable")
    offset = 32
    commands = set()
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", image, offset)
        if size < 8 or offset + size > 32 + length:
            sys.exit(f"{output}: invalid Mach-O load command")
        commands.add(cmd)
        offset += size
    # The project format uses dyld's LC_MAIN entry but imports no libraries.
    if (offset != 32 + length or not {0x80000028, 0x1D} <= commands or
            commands - {0x19, 0x80000022, 0xE, 0x32, 0x80000028, 0x1D}):
        sys.exit(f"{output}: unexpected Mach-O load commands: {commands}")


def smoke(root):
    cases = [
        ("true", [], b"", 0, b""),
        ("false", [], b"", 1, b""),
        ("echo", ["hello"], b"", 0, b"hello\n"),
        ("cat", [], b"a\0b\n", 0, b"a\0b\n"),
        ("basename", ["/tmp/file"], b"", 0, b"file\n"),
        ("dirname", ["/tmp/file"], b"", 0, b"/tmp\n"),
        ("head", ["-n", "1"], b"a\nb\n", 0, b"a\n"),
        ("tail", ["-n", "1"], b"a\nb\n", 0, b"b\n"),
        ("uniq", [], b"a\na\nb\n", 0, b"a\nb\n"),
        ("cut", ["-d", ":", "-f", "2"], b"x:y\n", 0, b"y\n"),
        ("bc", [], b"2+3\n123\n2*3\n", 0, b"5\n123\n6\n"),
        ("hexdump", ["-C"], b"ab", 0, b"00000000  61 62                                            |ab|\n00000002\n"),
        ("base64", [], b"hello\n", 0, b"aGVsbG8K\n"),
        ("wc", ["-l"], b"a\nb\n", 0, b"2\n"),
        ("sort", [], b"b\na\n", 0, b"a\nb\n"),
        ("grep", ["yes"], b"no\nyes\n", 0, b"yes\n"),
    ]
    for name, args, data, status, output in cases:
        result = subprocess.run([root / name, *args], input=data, capture_output=True, timeout=10)
        if (result.returncode, result.stdout, result.stderr) != (status, output, b""):
            sys.exit(f"{name}: unexpected execution result {result}")
    print(f"{len(cases)} native execution checks passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("bootstrap", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--runtime", required=True)
    parser.add_argument("--tools", required=True)
    parser.add_argument("--adapters", nargs="+", type=Path, required=True)
    parser.add_argument("--group", nargs=2, action="append")
    args = parser.parse_args()
    root = args.root.resolve()
    adapters = {f"src/platform/macos/{obj.stem}.c": obj for obj in args.adapters}
    # Without LLVM dead stripping, link the HTTP adapter only for TLS clients.
    runtime = set(args.runtime.split()) - {HTTP}
    sources = runtime | set(args.compiler.split()) | {"src/tools/ncc.c", START}
    compiler = args.bootstrap.resolve()
    for stage in (1, 2, 3):
        built = objects(compiler, root / f"stage{stage}", sources, adapters)
        output = root / f"stage{stage}" / "ncc" if stage < 3 else root / "ncc"
        link(compiler, output, [built[src] for src in sorted(sources)])
        if stage == 3:
            for src in sorted(sources):
                if built[src].read_bytes() != previous[src].read_bytes():
                    sys.exit(f"stage 2/3 object mismatch: {src}")
            if output.read_bytes() != compiler.read_bytes():
                sys.exit("stage 2/3 compiler mismatch")
        print(f"stage {stage}: {output}", flush=True)
        previous, compiler = built, output
    print("stage 2 and 3 objects and compilers are byte-identical", flush=True)

    groups = {tool: set(files.split()) for tools, files in args.group for tool in tools.split()}
    plans = {}
    for tool in args.tools.split():
        if tool in ("ncc", "rg"):
            continue
        entry = "ping" if tool == "ping6" else tool
        inputs = runtime | groups.get(tool, set()) | {START, f"src/tools/{entry}.c"}
        if TLS in inputs:
            inputs.add(HTTP)
        else:
            inputs.discard(HTTP)
        plans[tool] = inputs
    all_sources = set().union(*plans.values())
    built.update(objects(compiler, root / "tools", all_sources - built.keys(), adapters))
    for tool, inputs in plans.items():
        link(compiler, root / tool, [built[src] for src in sorted(inputs)])
    if "rg" in args.tools.split():
        alias = root / "rg"
        if not alias.is_symlink():
            alias.symlink_to("ripgrep")
        if not alias.samefile(root / "ripgrep"):
            sys.exit(f"incorrect alias: {alias}")
    print(f"{len(args.tools.split())} macOS tools built with no external assembler or linker")
    smoke(root)


if __name__ == "__main__":
    main()
