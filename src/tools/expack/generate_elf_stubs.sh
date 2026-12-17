#!/bin/sh
set -eu

output_file=${1:-src/tools/expack/elf_stubs.inc}
build_dir=${BUILD_DIR:-build/expack-elf-stubs}
cc=${CC:-$(command -v clang 2>/dev/null || command -v cc)}
template_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
template_file=$template_dir/elf_stub_template.c
linker_script=$build_dir/elf_stub.ld

mkdir -p "$build_dir"
cat > "$linker_script" <<'EOF'
ENTRY(_start)
PHDRS
{
    text PT_LOAD FILEHDR PHDRS FLAGS(5);
}
SECTIONS
{
    . = 0x400000 + SIZEOF_HEADERS;
    .text : SUBALIGN(1) {
        *(.text*)
        *(.rodata*)
        *(.payload*)
    } :text
    /DISCARD/ : {
        *(.comment*)
        *(.note*)
        *(.note.*)
        *(.eh_frame*)
        *(.eh_frame_hdr*)
        *(.gnu*)
        *(.rela*)
        *(.data*)
        *(.bss*)
    }
}
EOF

generate() {
    variant=$1
    shift
    "$cc" -Oz -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables \
        -fno-asynchronous-unwind-tables -nostdlib -fno-pie -no-pie "$@" \
        -Wl,--build-id=none -Wl,-T,"$linker_script" "$template_file" -o "$build_dir/$variant"
python3 - "$build_dir/$variant" "$variant" <<'PY'
import pathlib
import struct
import subprocess
import sys

stub_path = pathlib.Path(sys.argv[1])
variant = sys.argv[2]
data = stub_path.read_bytes()
symbols = {}
for line in subprocess.check_output(["nm", "-n", str(stub_path)], text=True).splitlines():
    parts = line.split()
    if len(parts) >= 3:
        symbols[parts[2]] = int(parts[0], 16)
if "payload_start" not in symbols:
    raise SystemExit("missing payload_start symbol")
if symbols.get("_start") != 0x400000 + 120:
    raise SystemExit("runner entry must immediately follow the ELF headers")
phoff = struct.unpack_from("<Q", data, 32)[0]
phentsize = struct.unpack_from("<H", data, 54)[0]
phnum = struct.unpack_from("<H", data, 56)[0]
payload_file_offset = None
for index in range(phnum):
    offset = phoff + index * phentsize
    if struct.unpack_from("<I", data, offset)[0] == 1:
        segment_offset = struct.unpack_from("<Q", data, offset + 8)[0]
        segment_vaddr = struct.unpack_from("<Q", data, offset + 16)[0]
        payload_file_offset = segment_offset + symbols["payload_start"] - segment_vaddr
        break
if payload_file_offset is None:
    raise SystemExit("missing load segment")
stub = data[120:payload_file_offset]
payload_marker = bytes.fromhex("1122334455667788")
original_marker = bytes.fromhex("8877665544332211")
payload_offset = stub.find(payload_marker)
original_offset = stub.find(original_marker)
if stub.count(payload_marker) != 1 or stub.count(original_marker) != 1:
    raise SystemExit("expected one of each size patch marker")
prefix = "EXPACK_" + variant.upper()
lines = [f"#define {prefix}_PAYLOAD_SIZE_OFFSET {payload_offset}U",
         f"#define {prefix}_ORIGINAL_SIZE_OFFSET {original_offset}U",
         f"static const unsigned char expack_{variant}_stub_x86_64[] = {{"]
# Compact decimal initializers also fit ncc's 8192-byte IR line.
for offset in range(0, len(stub), 24):
    chunk = stub[offset:offset + 24]
    suffix = "," if offset + 24 < len(stub) else ""
    lines.append("    " + ",".join(str(byte) for byte in chunk) + suffix)
print("\n".join(lines) + "\n};")
print(f"{variant}: {len(stub)} bytes", file=sys.stderr)
PY
}
{
    echo '/* Generated from elf_stub_template.c by generate_elf_stubs.sh. */'
    generate deflate_bcj -DEXPACK_RIP=0
    generate deflate_bcj_rip -DEXPACK_RIP=1
    # SUBALIGN(1) cannot guarantee alignment for vector loads of model constants.
    generate lzma1_bcj_rip -DEXPACK_RIP=1 -DEXPACK_LZMA1 -mgeneral-regs-only
} > "$build_dir/elf_stubs.inc"
cp "$build_dir/elf_stubs.inc" "$output_file"
