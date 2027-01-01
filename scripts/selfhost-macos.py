"""Bootstrap ncc on Darwin, check the compiler fixed point and build the Mac tools."""

import argparse
import csv
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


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


def link(compiler, output, inputs, map_path=None):
    args = [f"-Wl,--map={map_path}"] if map_path else []
    ncc(compiler, "-nostdlib", "-Wl,--macho-compact", *args, *inputs, "-o", output)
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
    return image


def size_row(tool, image, map_path, owners):
    _, _, _, _, count, length = struct.unpack_from("<6I", image)
    sections = {}
    offset = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", image, offset)
        if cmd == 0x19:
            for i in range(struct.unpack_from("<I", image, offset + 64)[0]):
                start = offset + 72 + 80 * i
                name = image[start:start+16].split(b"\0")[0].decode()
                sections[name] = struct.unpack_from("<Q", image, start + 40)[0]
        elif cmd == 0x1D:
            signature = struct.unpack_from("<I", image, offset + 12)[0]
        elif cmd == 0x80000022:
            rebase = struct.unpack_from("<I", image, offset + 12)[0]
        offset += size

    payload = {key: 0 for key in ("tool", "runtime", "startup", "support")}
    stats = {}
    for line in map_path.read_text().splitlines():
        if line.startswith("input-section "):
            _, _, amount, section, obj = line.split(" ", 4)
            if section not in ("__DATA,__bss", "__DATA,__common"):
                payload[owners[Path(obj)]] += int(amount)
        elif line.startswith("input-padding "):
            _, amount, obj = line.split(" ", 2)
            payload[owners[Path(obj)]] -= int(amount)
        elif line.startswith("folded functions/bytes: "):
            stats["folded_functions"], stats["folded_bytes"] = map(int, line.split(": ")[1].split("/"))
        elif line.startswith("discarded text: "):
            stats["discarded_text"] = int(line.split(": ")[1])
        elif line.startswith("relocations: "):
            stats["relocations"] = int(line.split(": ")[1])
    bss = sections.pop("__bss", 0)
    section_padding = sum(sections.values()) - sum(payload.values())
    headers = 32 + length
    file_padding = len(image) - headers - sum(sections.values()) - signature - rebase
    if min(section_padding, file_padding, *payload.values()) < 0 or len(stats) != 4 or not payload["tool"]:
        sys.exit(f"{tool}: inconsistent Mach-O map or file layout")
    return dict(name=tool, file=len(image), text=sections["__text"], const=sections.get("__const", 0),
                cstring=sections.get("__cstring", 0), data=sections.get("__data", 0), bss=bss,
                **payload, headers=headers, section_padding=section_padding, file_padding=file_padding,
                rebase=rebase, signature=signature, **stats)


def write_sizes(path, rows):
    rows.sort(key=lambda row: row["name"])
    total = sum(row["file"] for row in rows)
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    print(f"{path}: {len(rows)} executables, {total:,} file bytes")
    for key in ("text", "runtime", "startup", "section_padding", "file_padding", "discarded_text", "folded_bytes"):
        print(f"  {key}: {sum(row[key] for row in rows):,}")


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
    parser.add_argument("--size-report", action="store_true")
    args = parser.parse_args()
    root = args.root.resolve()
    adapters = {f"src/platform/macos/{obj.stem}.c": obj for obj in args.adapters}
    # Without LLVM dead stripping, link the HTTP adapter only for TLS clients.
    runtime = set(args.runtime.split()) - {HTTP}
    sources = runtime | set(args.compiler.split()) | {"src/tools/ncc.c", START}
    rows = []

    def link_tool(tool, inputs):
        objects_in_order = [built[src] for src in sorted(inputs)]
        if not args.size_report:
            link(compiler, root / tool, objects_in_order)
            return
        owners = {}
        for src in inputs:
            if src == START:
                owner = "startup"
            elif src in runtime or src == HTTP:
                owner = "runtime"
            elif src.startswith("src/tools/") or (tool == "ncc" and src.startswith("src/compiler/")):
                owner = "tool"
            else:
                owner = "support"
            owners[built[src]] = owner
        with tempfile.TemporaryDirectory(dir=root) as directory:
            map_path = Path(directory) / "link.map"
            image = link(compiler, root / tool, objects_in_order, map_path)
            rows.append(size_row(tool, image, map_path, owners))

    compiler = args.bootstrap.resolve()
    for stage in (1, 2, 3):
        built = objects(compiler, root / f"stage{stage}", sources, adapters)
        output = root / f"stage{stage}" / "ncc" if stage < 3 else root / "ncc"
        if stage == 3:
            link_tool("ncc", sources)
        else:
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
        link_tool(tool, inputs)
    if "rg" in args.tools.split():
        alias = root / "rg"
        if not alias.is_symlink():
            alias.symlink_to("ripgrep")
        if not alias.samefile(root / "ripgrep"):
            sys.exit(f"incorrect alias: {alias}")
    print(f"{len(args.tools.split())} macOS tools built with no external assembler or linker")
    smoke(root)
    if args.size_report:
        write_sizes(root / "sizes.csv", rows)


if __name__ == "__main__":
    main()
