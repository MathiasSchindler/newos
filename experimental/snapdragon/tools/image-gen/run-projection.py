"""Build and execute a native Qwen HTP probe on Windows ARM64."""

import argparse
import hashlib
from importlib import import_module
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
REPO = ROOT.parent.parent
RUNTIME_FILES = ("QnnHtp.dll", "QnnHtpPrepare.dll", "QnnHtpV73Stub.dll",
                 "libQnnHtpV73Skel.so", "libqnnhtpv73.cat")


def checksum(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def partition_graph_checksum(path, side, prefill=False):
    width, head_dim, prefix, layers = 4096, 128, 32, 2
    rows = side * side
    tag = hashlib.sha256()
    with path.open("rb") as source:
        header = source.read(16)
        if header != struct.pack("<8sII", b"QWBLK003" if prefill else b"QWBLK002", rows, prefix):
            raise ValueError("Partition archive header does not match the requested shape")
        tag.update(header)
        source.seek(layers * 4 * width * 2, 1)
        tag.update(source.read(2 * rows * head_dim))
        source.seek((1 + layers) * rows * width * 2, 1)
        if prefill:
            source.seek(4 * width * 2, 1)
            tag.update(source.read(2 * prefix * head_dim))
            source.seek(prefix * width * 2, 1)
        for _ in range(layers):
            tag.update(source.read(2 * head_dim * 2))
            source.seek(2 * prefix * width * 2, 1)
        remaining = layers * (13 * width * width + 11 * width * 4)
        if path.stat().st_size - source.tell() != remaining:
            raise ValueError("Partition archive has an inconsistent weight layout")
        while data := source.read(1024 * 1024):
            tag.update(data)
    return tag.hexdigest()


def run(data_dir, build, runtime, block=None, partition=False, restore_from=None, fixture=None, prefill=False):
    fetcher = import_module("fetch-projection")
    tag = "partition" if partition else "block" if block else "projection"
    default_name = (f"prefill-{block}-w8.bin" if prefill else f"partition-{block}-w8.bin" if partition
                    else f"block0-{block}-w8.bin" if block else "block0-to-q.bf16")
    weights = fixture or data_dir / default_name
    digest = fetcher.TENSOR_SHA256
    if block:
        supplies = import_module("fetch-block")
        metadata = json.loads(weights.with_suffix(".json").read_text(encoding="utf-8"))
        if (metadata["revision"] != fetcher.REVISION or metadata["reference"] != "numpy-packed-w8"
                or metadata["source_sha256"] != supplies.SOURCE_SHA256
                or metadata["rows"] != block * block or metadata["prefix_rows"] != 32
                or metadata["bytes"] != weights.stat().st_size or metadata.get("blocks", 1) != (2 if partition else 1)
                or bool(metadata.get("htp_prefill", False)) != prefill
                or (partition and metadata["second_source_sha256"] != supplies.SECOND_SHA256)
                or (metadata.get("prefix") == "external-encoder-embeddings"
                    and metadata["text_projection_sha256"] != supplies.TEXT_SHA256)):
            raise ValueError("Invalid block fixture metadata")
        digest = metadata["sha256"]
    if checksum(weights) != digest:
        raise ValueError("Benchmark data SHA-256 did not match")
    if build == runtime:
        raise ValueError("Use a separate build directory; do not modify the installed runtime")
    log = build / f"{tag}.log"
    if log.exists():
        raise FileExistsError(f"Choose a fresh --build to preserve {log}")
    build.mkdir(parents=True, exist_ok=True)
    for name in RUNTIME_FILES:
        shutil.copyfile(runtime / name, build / name)
    context = build / "partition.qnnctx"
    receipt = context.with_suffix(".json")
    if context.exists() or receipt.exists():
        raise FileExistsError("Choose a fresh --build for partition context artifacts")
    identity = {} if not partition else dict(
        graph_sha256=partition_graph_checksum(weights, block, prefill),
        runtime_sha256={name: checksum(build / name) for name in RUNTIME_FILES},
    )
    if restore_from:
        stored = json.loads(restore_from.with_suffix(".json").read_text(encoding="utf-8"))
        if stored != dict(identity, context_sha256=checksum(restore_from)):
            raise ValueError("Partition context did not match fixture, runtime or SHA-256")
        shutil.copyfile(restore_from, context)
        if checksum(context) != stored["context_sha256"]:
            raise ValueError("Staged partition context did not match SHA-256")
    binary = build_native(build, f"image-{tag}", f"{'block' if block else 'projection'}_probe.c")
    with weights.open("rb") as source, log.open("xb") as output:
        result = subprocess.run([str(binary)], cwd=build, stdin=source, stdout=output, stderr=subprocess.STDOUT,
                                timeout=180)
    text = log.read_text(encoding="utf-8", errors="replace")
    print(text, end="")
    marker = f"PASS Qwen W8 cached-prefix HTP {tag}" if block else "PASS real-weight Qwen W8 HTP projection"
    if result.returncode or marker not in text:
        raise RuntimeError(f"Hardware {tag} failed; see {log}")
    if prefill and "PASS native prefix cache reused by target graph via the same RPC handles" not in text:
        raise RuntimeError(f"Hardware prefix-cache evidence missing; see {log}")
    if partition:
        required = "Partition read and restore us:" if restore_from else "Serialized partition payload bytes:"
        if required not in text:
            raise RuntimeError(f"Required serialization/restore evidence missing; see {log}")
        with receipt.open("x", encoding="utf-8") as output:
            json.dump(dict(identity, context_sha256=checksum(context)), output, indent=2)
            output.write("\n")


def build_native(build, name, source, defines=()):
    clang = Path(shutil.which("clang") or "")
    if not clang.is_file():
        raise FileNotFoundError("clang")
    gui = source == "image_gui.c"
    imports = ("kernel32", "user32", "gdi32", "comdlg32") if gui else ("kernel32",)
    libraries = []
    for library in imports:
        path = build / f"lib{library}.a"
        subprocess.run([str(clang.with_name("llvm-dlltool.exe")), "-m", "arm64", "-d",
                        str(ROOT / f"src/shared/imports/{library}.def"), "-l", str(path)], check=True, timeout=30)
        libraries.append(str(path))
    target = "--target=aarch64-w64-windows-gnu"
    stack = build / "chkstk.obj"
    subprocess.run([str(clang), target, "-c", str(REPO / "src/arch/aarch64/windows/chkstk.S"), "-o", str(stack)],
                   check=True, timeout=30)
    binary = build / f"{name}.exe"
    shared = []
    if gui or source == "image_runtime.c":
        shared = ["-I" + str(REPO / "src/shared"), "-march=armv8-a+crypto",
                  "-DNEWOS_CRYPTO_SHA256_ENABLE_ARM_SHA=1", str(REPO / "src/shared/crypto/sha256.c")]
    if gui:
        shared += ["-mwindows", "-ffp-contract=off",
                   *(str(REPO / "src/shared" / file) for file in
                     ("math/math.c", "compression/zlib.c", "compression/crc32.c"))]
    subprocess.run([str(clang), target, "-std=c11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-O2",
                    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
                    "-fno-asynchronous-unwind-tables", "-nostdlib", "-fuse-ld=lld",
                    "-Wl,-e,mainCRTStartup", "-Wl,--no-insert-timestamp", "-I" + str(ROOT / "src/shared"),
                    *("-D" + define for define in defines),
                    str(ROOT / "src/tools/image-gen" / source), *shared, str(stack),
                    *libraries, "-o", str(binary)], check=True, timeout=60)
    audit = subprocess.run([str(clang.with_name("llvm-readobj.exe")), "--file-headers", "--coff-imports", str(binary)],
                           capture_output=True, text=True, check=True, timeout=30).stdout
    if ("IMAGE_FILE_MACHINE_ARM64" not in audit
            or {dll.lower() for dll in re.findall(r"^\s*Name: (.+\.dll)\s*$", audit, re.M)}
            != {library + ".dll" for library in imports}
            or not re.search(r"^\s*ExceptionTableRVA: 0x0\s*$", audit, re.M)
            or not re.search(r"^\s*CLRRuntimeHeaderRVA: 0x0\s*$", audit, re.M)):
        raise RuntimeError(f"Native binary failed ARM64/no-CRT audit\n{audit}")
    return binary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=Path(r"D:\newos-data\image-gen"))
    parser.add_argument("--build", type=Path, default=ROOT / "build/image-gen")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build")
    parser.add_argument("--block", type=int, choices=(16, 32), help="Run the full block at a 16- or 32-square latent grid")
    parser.add_argument("--partition", action="store_true", help="Use two consecutive blocks; requires --block")
    parser.add_argument("--restore-from", type=Path, help="Replay a verified partition context in a new process")
    parser.add_argument("--fixture", type=Path, help="Override the block or partition fixture path")
    parser.add_argument("--htp-prefill", action="store_true", help="Generate the prefix cache on HTP, not in the fixture")
    args = parser.parse_args()
    if args.partition and not args.block:
        parser.error("--partition requires --block")
    if args.restore_from and not args.partition:
        parser.error("--restore-from requires --partition")
    if args.fixture and not args.block:
        parser.error("--fixture requires --block")
    if args.htp_prefill and not args.partition:
        parser.error("--htp-prefill requires --partition")
    run(args.data.resolve(), args.build.resolve(), args.runtime.resolve(), args.block, args.partition,
        args.restore_from.resolve(strict=True) if args.restore_from else None,
        args.fixture.resolve(strict=True) if args.fixture else None, args.htp_prefill)
