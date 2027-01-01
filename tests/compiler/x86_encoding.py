"""Usage: python3 tests/compiler/x86_encoding.py NCC WORK_DIR"""

import os
from pathlib import Path
import struct
import subprocess
import sys


ncc, work = map(Path, sys.argv[1:])
work.mkdir(parents=True, exist_ok=True)
source = work / "encoding.s"
obj = work / "encoding.o"


def assemble(code, valid=True):
    source.write_text(".text\n" + code + "\n")
    result = subprocess.run(
        [ncc.resolve(), "--target", "linux-x86_64", "--strict-integrated", "-c", source, "-o", obj],
        env=dict(os.environ, PATH="", TMPDIR=str(work.resolve())),
        capture_output=True, text=True, timeout=180,
    )
    assert result.returncode == (0 if valid else 1), (code, result.stderr)
    if not valid:
        return
    data = obj.read_bytes()
    offset, = struct.unpack_from("<Q", data, 40)
    size, count, names = struct.unpack_from("<HHH", data, 58)
    headers = [struct.unpack_from("<II6Q", data, offset + i * size) for i in range(count)]
    sections = {}
    for header in headers:
        start = headers[names][4] + header[0]
        name = data[start:data.index(b"\0", start)].decode()
        sections[name] = data[header[4]:header[4] + header[5]]
    return sections


# Clang x86_64-linux-gnu encodings, including zero displacement on r13,
# SIB with r12 as an index, byte-register REX, and a trailing immediate.
cases = [
    ("mov (%rsp), %rax", "48 8b 04 24"),
    ("lea 16(%rsp,%rax,8), %rax", "48 8d 44 c4 10"),
    ("leaq -129(%r13,%r12,4), %r15", "4f 8d bc a5 7f ff ff ff"),
    ("movq (%r13), %r12", "4d 8b 65 00"),
    ("movw %r15w, 127(%r12)", "66 45 89 7c 24 7f"),
    ("movb %sil, (%rdi)", "40 88 37"),
    ("movzbl %bpl, %edi", "40 0f b6 fd"),
    ("movq $4294967295, %rax", "48 b8 ff ff ff ff 00 00 00 00"),
    ("movabsq $-9223372036854775808, %r8", "49 b8 00 00 00 00 00 00 00 80"),
    ("imulq $256, %r8, %r9", "4d 69 c8 00 01 00 00"),
    ("shrdq $17, %rdx, %rax", "48 0f ac d0 11"),
    ("salq %cl, %rax", "48 d3 e0"),
    ("adcq $0, %rdx", "48 83 d2 00"),
    ("setne %r11b", "41 0f 95 c3"),
    ("lock xaddw %ax, (%rcx)", "66 f0 0f c1 01"),
    ("lock cmpxchgq %rdx, (%rcx)", "f0 48 0f b1 11"),
    ("movq %rax, %xmm5", "66 48 0f 6e e8"),
    ("cvttsd2siq %xmm0, %rax", "f2 48 0f 2c c0"),
    ("mfence", "0f ae f0"),
    ("rep movsb", "f3 a4"),
    ("syscall", "0f 05"),
    ("movq $-8, datum+16(%rip)", "48 c7 05 00 00 00 00 f8 ff ff ff"),
]
sections = assemble("\n".join(line for line, _ in cases))
text = sections[".text"]
assert text == bytes.fromhex(" ".join(code for _, code in cases))
offset, info, addend = struct.unpack("<QQq", sections[".rela.text"])
assert (offset, info & 0xffffffff, addend) == (len(text) - 8, 2, 8)

sections = assemble("call forward\njnz 1f\n2:\njmp 2b\n1:\nforward:\nret")
assert sections[".text"] == bytes.fromhex("e8 0b000000 0f85 05000000 e9 fbffffff c3")
symbols = struct.iter_unpack("<IBBHQQ", sections[".symtab"])
bindings = {sections[".strtab"][name:].split(b"\0")[0]: info >> 4 for name, info, *_ in symbols}
assert bindings[b"forward"] == 0

for invalid in (
    "movq %r8d, %rax", "movq (%al), %rax", "movq (%rcx)junk, %rax",
    "leaq (%r8,%rsp,4), %rax", "leaq (%r8,%r9,3), %rax", "salq %dl, %rax",
    "movq $2147483648, (%rax)", "imulq $2147483648, %rax, %rax",
    "lock xaddq %rcx, %rax", "call *%eax", "jmp bad, extra",
):
    assemble(invalid, valid=False)

print("x86-64 integrated encoder checks passed")
