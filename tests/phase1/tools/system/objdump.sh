#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"
phase1_setup objdump
dump="$TEST_BIN_DIR/objdump"
cd "$WORK_DIR"

reject() {
    status=0
    "$dump" "$@" > output 2> error || status=$?
    assert_exit_code "$status" 1 "objdump $*"
    [ -s error ] || fail "missing objdump diagnostic: $*"
}

zeros() {
    dd if=/dev/zero bs="$1" count=1 2>/dev/null
}

# A 272-byte Mach-O with LC_SEGMENT_64, LC_MAIN, LC_SYMTAB and 12 code bytes.
slice() {
    printf '\317\372\355\376'
    if [ "$1" = arm ]; then printf '\014'; else printf '\007'; fi
    printf '\000\000\001'; zeros 4
    printf '\002\000\000\000\003\000\000\000\310\000\000\000'; zeros 8
    printf '\031\000\000\000\230\000\000\000__TEXT'; zeros 10
    printf '\000\020'; zeros 6; printf '\000\020'; zeros 14
    printf '\020\001'; zeros 6
    printf '\007\000\000\000\005\000\000\000\001'; zeros 7
    printf '__text'; zeros 10; printf '__TEXT'; zeros 10
    printf '\350\020'; zeros 6; printf '\014'; zeros 7
    printf '\350'; zeros 15; printf '\000\004\000\200'; zeros 12
    printf '\050\000\000\200\030\000\000\000\350'; zeros 15
    printf '\002\000\000\000\030\000\000\000\364\000\000\000\001\000\000\000\004\001\000\000\014\000\000\000'
    if [ "$1" = arm ]; then
        printf '\020\140\020\116\300\003\137\326\377\377\377\377'
    else
        printf '\110\213\104\213\360\303\350\372\377\377\377\017'
    fi
    printf '\001\000\000\000\017\001\000\000\350\020'; zeros 6
    printf '\000_foo'; zeros 7
}
slice arm > arm
slice x86 > x86
{
    printf '\312\376\272\276\000\000\000\002'
    printf '\001\000\000\007'; zeros 4
    printf '\000\000\000\100\000\000\001\020\000\000\000\004'
    printf '\001\000\000\014'; zeros 4
    printf '\000\000\001\120\000\000\001\020\000\000\000\004'
    zeros 16
    cat x86 arm
} > fat

"$dump" -fd -j __text --disassemble=foo fat > output
assert_file_contains output '^start address 0x10e8$' "Mach-O entry translation"
assert_file_contains output '^0x10e8 <_foo>:' "Mach-O symbol or preferred slice missing"
assert_file_contains output 'tbl.*v16\.16b, { v0\.16b, v1\.16b, v2\.16b, v3\.16b }, v16\.16b' "NEON table operands"
assert_file_contains output '\.inst.*0xffffffff' "unknown ARM instruction"
"$dump" --arch=x86_64 --function _foo --no-show-raw-insn --json fat > output
assert_file_contains output '"mnemonic":"mov","operands":"rax, qword ptr \[rbx + rcx\*4 - 0x10\]","symbol":"_foo"' "x86 SIB operands"
assert_file_contains output '"mnemonic":"call","operands":"0x10ed"' "x86 relative call target"
assert_file_contains output '"mnemonic":".byte","operands":"0xf"' "truncated x86 instruction"
if grep -q '"bytes":' output; then fail "raw bytes not suppressed"; fi
"$dump" --json -s --section=__TEXT,__text arm > output
assert_file_contains output '"event":"contents".*"bytes":"10 60 10 4e c0 03 5f d6 ff ff ff ff"' "JSON section dump"
printf 'newos macho linker map\nsymbol 0x10ec 4 __TEXT,__text _mapped probe.o\n' > arm.map
"$dump" --map arm.map --function=mapped --json arm > output
assert_file_contains output '"mnemonic":"ret".*"symbol":"_mapped"' "map function selection"
assert_text_equals "$(grep -c '"event":"instruction"' output)" 1 "map function length"
reject --arch=x86-64 arm
reject --function=missing arm
reject -j missing arm
reject --start-address=18446744073709551616 arm
reject --stop-address=0x10000000000000000 arm
reject --stop-address=8 --start-address=8 arm
cp fat short
printf '\000\000\000\340' | dd of=short bs=1 seek=40 conv=notrunc 2>/dev/null
reject -d short arm
assert_file_contains output '0x10ec:.*ret' "did not continue after invalid slice"
cp arm bad
printf '\227' | dd of=bad bs=1 seek=36 conv=notrunc 2>/dev/null
reject -h bad
cp arm bad
printf '\014' | dd of=bad bs=1 seek=244 conv=notrunc 2>/dev/null
reject -t bad
cp arm bad
printf '\033\377' | dd of=bad bs=1 seek=262 conv=notrunc 2>/dev/null
"$dump" --json -t bad > output
assert_file_contains output '"name":"_\\u001b\\u00ffo"' "object name not escaped"

# Sectionless ELF64: a five-byte call starts at byte 16383 of the executable LOAD.
{
    printf '\177ELF\002\001\001'; zeros 9
    printf '\002\000\076\000\001\000\000\000\000\020'; zeros 6
    printf '\100'; zeros 19; printf '\100\000\070\000\001'; zeros 7
    printf '\001\000\000\000\005\000\000\000\170'; zeros 7
    printf '\000\020'; zeros 14
    printf '\006\100'; zeros 6; printf '\006\100'; zeros 6; printf '\001'; zeros 7
    zeros 16383 | LC_ALL=C tr '\000' '\220'
    printf '\350\000\000\000\000\303\110'
} > elf
"$dump" -d elf > output
assert_file_contains output '^0x4fff:.*e8 00 00 00 00.*call.*0x5004$' "instruction spanning two blocks"
assert_file_contains output '^0x5004:.*ret$' "incorrect next instruction address"
assert_file_contains output '^0x5005:.*\.byte.*0x48$' "incomplete final REX prefix"
printf 'newos linker map\n0x4fff 6 .text.startup.example example.o\n' > elf.map
"$dump" --map elf.map --function example elf > output
assert_file_contains output '^0x4fff <example>:' "sectionless ELF map label"
reject --map arm.map elf
status=0
"$dump" -d arm >&- 2> error || status=$?
assert_exit_code "$status" 1 "closed output"
assert_file_contains error 'write error' "missing write diagnostic"

if command -v clang >/dev/null && printf '.text\n.globl test\ntest:\n call other\n ret\n' |
    clang -target x86_64-linux-gnu -c -x assembler -o reloc.o - 2>/dev/null; then
    "$dump" --json -rt -j .text reloc.o > output
    assert_file_contains output '"event":"symbol".*"name":"test"' "ELF symbol event"
    assert_file_contains output '"type":"R_X86_64_PLT32".*"symbol":"other","addend":-4' "ELF RELA decoding"
fi
