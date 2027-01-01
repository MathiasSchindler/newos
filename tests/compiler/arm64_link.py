"""Usage: python3 tests/compiler/arm64_link.py LINKER NCC WORK_DIR (requires clang)."""

import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys


linker, ncc, work = map(Path, sys.argv[1:])
work.mkdir(parents=True, exist_ok=True)
clang = os.environ.get("CLANG", "clang")
target = "--target=elf64-aarch64"


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, text=True, timeout=180)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode == 1 and error in result.stderr, (args, result.stderr)


def assemble(name, source, arch="aarch64"):
    assembly = work / (name + ".s")
    obj = work / (name + ".o")
    assembly.write_text(source)
    run(clang, f"--target={arch}-linux-gnu", "-c", assembly, "-o", obj)
    return obj


def image(path, kind):
    blob = path.read_bytes()
    assert blob[:7] == b"\x7fELF\x02\x01\x01"
    assert struct.unpack_from("<HH", blob, 16) == (kind, 183)
    entry, phoff = struct.unpack_from("<QQ", blob, 24)
    assert struct.unpack_from("<HH", blob, 54) == (56, 2)
    rx, rw = [struct.unpack_from("<II6Q", blob, phoff + i * 56) for i in range(2)]
    assert rx[:3] == (1, 5, 0) and rw[:2] == (1, 6)
    assert rx[3] <= entry < rx[3] + rx[5] and entry % 4 == 0
    assert rx[7] == rw[7] == 65536 and rw[3] % 65536 == rw[2] % 65536 == 0
    assert rx[3] + rx[6] <= rw[3] and rw[2] + rw[5] <= len(blob)
    return blob, entry, entry - rx[3], rw


# Exercise the real Linux startup, including the store to the BSS environment slot.
crt = work / "crt.o"
guard = work / "guard.o"
run(clang, "--target=aarch64-linux-gnu", "-c", "src/arch/aarch64/linux/crt0.S", "-o", crt)
run(clang, "--target=aarch64-linux-gnu", "-fPIE", "-ffreestanding", "-fno-stack-protector",
    "-Oz", "-ffunction-sections", "-fdata-sections", "-Isrc/shared", "-Isrc/platform/linux",
    "-Isrc/platform/common", "-Isrc/arch/aarch64/linux", "-c", "src/platform/linux/stack_guard.c", "-o", guard)
source = work / "main.c"
source.write_text("int value=42;\nint main(void){ return value; }\n")
main = work / "main.o"
run(ncc, "--target", "linux-aarch64", "-c", source, "-o", main)
pie = work / "pie"
run(linker, "-m", "aarch64linux", "--static-pie", "--gc-sections", crt, guard, main, "-o", pie)
data, _, _, rw = image(pie, 3)
assert data[rw[2]] == 42 and rw[6] >= 20
if platform.system() == "Linux" and platform.machine() == "aarch64":
    assert subprocess.run([pie], timeout=180).returncode == 42
elif shutil.which("qemu-aarch64"):
    assert subprocess.run(["qemu-aarch64", pie], timeout=180).returncode == 42

helper = assemble("helper", ".text\n.global helper\nhelper: ret\n")
probe = assemble("probe", """
.text
.global _start
_start:
    adrp x8, payload+4096
    add x9, x8, :lo12:payload+4104
    ldrb w10, [x8, :lo12:payload+4097]
    ldrh w11, [x8, :lo12:payload+4098]
    ldr w12, [x8, :lo12:payload+4100]
    ldr x13, [x8, :lo12:payload+4104]
    ldr q14, [x8, :lo12:payload+4112]
    bl helper
    b helper
.data
.balign 16
payload: .space 4128
.quad payload+4104
""")
exe = work / "exec"
run(linker, target, probe, helper, "-o", exe)
data, entry, offset, rw = image(exe, 2)
words = struct.unpack_from("<10I", data, offset)
pages = ((words[0] >> 29) & 3) | (((words[0] >> 5) & 0x7ffff) << 2)
assert (entry & ~4095) + pages * 4096 == rw[3] + 4096
assert [(w >> 10) & 4095 for w in words[1:7]] == [8, 1, 1, 1, 1, 1]
assert words[7:] == (0x94000002, 0x14000001, 0xd65f03c0)
assert int.from_bytes(data[rw[2] + 4128:][:8], "little") == rw[3] + 4104

bad = work / "bad"
run(linker, target, "--static-pie", probe, helper, "-o", bad, error="static PIE")
run(linker, target, probe, "-o", bad, error="undefined symbol: helper")
run(linker, probe, "-o", bad, error="expected ELF64 x86-64")
x86 = assemble("x86", ".text\n.global _start\n_start: ret\n", "x86_64")
run(linker, target, probe, helper, x86, "-o", bad, error="expected ELF64 AArch64")
for name, instruction, message in (
    ("overflow", "bl helper+134217728", "out of range"),
    ("unaligned", "ldr x1, [x0, :lo12:helper+1]", "unaligned"),
    ("opcode", ".reloc ., R_AARCH64_CALL26, helper\nnop", "invalid AArch64 branch"),
    ("got", "adrp x0, :got:helper", "unsupported AArch64 relocation"),
):
    obj = assemble(name, ".text\n.global _start\n.global helper\n_start:\n" + instruction + "\n")
    run(linker, target, obj, helper, "-o", bad, error=message)
print("AArch64 ELF static linker checks passed")
