# OBJDUMP

## NAME

**objdump** - inspect and disassemble object files and executables

## SYNOPSIS

```
objdump [-fhstrdD] [-j SECTION] [--arch ARCH] [--disassemble[=SYMBOL]]
        [--function SYMBOL] [--map FILE] [--start-address N] [--stop-address N]
        [--no-show-raw-insn] [--json] [--] FILE ...
```

## DESCRIPTION

`objdump` reads seekable files without loading or executing their code.
It supports little-endian ELF64 and Mach-O 64 (including universal binaries),
and PE32/PE32+ executable images. Both AArch64 and x86-64 decoders are built
in, regardless of the host CPU. With no output mode, it prints `-fh`.

## OPTIONS

- `-f`, `--file-headers` - file format, architecture and entry point. For
  Mach-O, the entry is the virtual address translated from `LC_MAIN`, or zero
  if absent. PE start address and text-mode section `vaddr` are RVAs.
- `-h`, `--section-headers` - section table. Use `--help` for usage.
- `-s`, `--full-contents` - file-backed bytes in rows of up to 16 bytes.
- `-t`, `--syms` - ELF symbol tables or Mach-O `LC_SYMTAB`.
- `-r`, `--reloc` - ELF REL/RELA or Mach-O section relocations. RELA
  records include signed addends. Not all relocation types have names.
- `-d`, `--disassemble` - disassemble code sections, with labels when
  available. For sectionless ELF files, executable `PT_LOAD` segments
  are available as `LOAD` for `-d` and `-s`; `-h` stays empty.
- `-D`, `--disassemble-all` - also interpret data sections as instructions.
  Zero-fill regions have no file bytes. PE disassembly skips raw alignment
  padding beyond a nonzero virtual size.
- `--disassemble=SYMBOL`, `--function SYMBOL` - disassemble one named code
  symbol. Mach-O accepts names with or without the initial underscore.
  A known size bounds the function; otherwise the next label in that
  section or its end is used. Local labels can shorten this estimate.
- `--map FILE` - supply disassembly labels from a matching newos linker map.
  Reads Mach-O `__TEXT,__text` symbols or ELF `.text.NAME` sections, including
  for stripped binaries. Use the map from the same build; address checks do
  not prove that a map belongs to a particular file. Does not change `-t`.
- `-j SECTION`, `--section SECTION` - select one section by name, e.g.
  `.text`, `__text` or `__TEXT,__text`. Applies to section, symbol,
  relocation, content and instruction views.
- `--arch ARCH` - select or require `arm64` (`aarch64`) or `x86_64`
  (`x86-64`). By default prefer the arm64/arm64e slice of a universal
  binary, otherwise the first slice. This never overrides the file's CPU.
- `--start-address N`, `--stop-address N` - restrict contents and instructions
  to virtual addresses in `[start, stop)`, decimal or `0x` hexadecimal. For
  PE, add the image base to the RVA. AArch64 starts round up to the next
  instruction boundary relative to the section. On x86-64, start at a known
  instruction boundary.
- `--no-show-raw-insn` - omit instruction bytes, leaving `-s` unchanged.
- `--json` - emit JSON Lines. `--` ends option parsing.

## EXAMPLES

```
objdump -fhtr kernel.o
objdump -d -j __text --arch=arm64 /usr/bin/true
objdump --function main --map objdump.map build/macos-aarch64/objdump
objdump -d --start-address=0x140001000 --stop-address=0x140001040 app.exe
objdump --json --no-show-raw-insn --disassemble=sum math.o
```

## LIMITATIONS

- The decoders cover common integer, branch, memory and selected SIMD
  operations, not the full ISAs. x86-64 uses Intel syntax. Unknown AArch64
  words print as `.inst`. Partial words and unsupported or truncated x86-64
  instructions fall back to `.byte`, advancing one byte. This can lose
  synchronization on x86-64. Data in executable ranges may resemble code.
  Relocations are displayed separately, not applied.
- PE symbols and relocations are unavailable (a notice in text mode, no
  such events in JSON). Raw COFF objects, archive traversal, DWARF and
  extended ELF section numbering are not supported.
- Limits per input include 64 universal slices, 4,096 load commands and
  sections, 1,048,576 symbols, 64 MiB of loaded string/symbol tables and
  map names, 4,096 bytes per name and 8,191 bytes per map line. Aggregate
  section bytes plus separate Mach-O relocations must fit the file or slice.
  Object inspection is not a complete format verifier.

## EXIT STATUS

Zero on success, one on invalid options, unavailable selections, unsupported
inputs, malformed required data or I/O errors. An input error does not
prevent inspection of later files. A write failure stops processing.
Raw instruction fallbacks are not errors.

## JSON Output

With `--json`, `objdump` emits JSON Lines using the common envelope documented
in `json-output`. Events include `file_header`, `section`, `symbol`,
`relocation`, `contents` and `instruction`. Contents and instructions include
`section`, `addr`, `size` and space-separated hex `bytes`. Instructions add
`architecture`, `mnemonic`, `operands` and, at a label, `symbol`.
`--no-show-raw-insn` omits `bytes` for instructions.

Example event:

```json
{"schema":"newos.tool.v1","tool":"objdump","stream":"stdout","event":"section","seq":1,"data":{"file":"true","format":"mach-o-64","index":0,"name":"__TEXT,__text","addr":4294968040,"offset":744,"size":10024,"type":"regular","flags":2147484672}}
```

