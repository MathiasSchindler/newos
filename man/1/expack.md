# EXPACK

## NAME

expack - pack an executable while keeping it directly executable

## SYNOPSIS

`expack` [`-q`] [`--fast` | `--best` | `--all`] `INPUT` [`OUTPUT`]

`expack` `--analyze` [`--fast` | `--best` | `--all`] `INPUT`

`expack` `--macho-container` [`--all`] `INPUT` [`OUTPUT`]

## DESCRIPTION

`expack` creates a new executable file from an existing executable image. If `OUTPUT` is omitted, the output path is `INPUT-pack`. The output format is selected from the detected input format: x86-64 ELF inputs produce a Linux x86-64 ELF stub, Mach-O inputs produce a Mach-O container, and PE32+ x86-64 inputs produce a PE/COFF self-extracting container.
The current ELF backend is implemented for x86-64 ELF executable and PIE inputs.
Before compression the ELF backend reconstructs a canonical execution image from the input ELF header, program header table, and loadable file ranges. Load segment file offsets are compacted while preserving each segment's virtual-address alignment rule. Program headers that point inside moved load segments are adjusted. Section headers, unreferenced trailing data, and gaps outside the executable image are omitted or zeroed. ELF inputs that intentionally overlap the ELF header tail with the first program header are preserved by treating section-header fields as ignored when no section table is present.
The output contains a small unpacking stub and an encoded copy of that execution image.
When run, the stub reconstructs the preprocessed executable image in an anonymous in-memory file and executes it with the original argument vector and environment.

For ELF the outer executable is a fixed-address `ET_EXEC` even if the original
executable is a static PIE. The unpacked image retains its original ELF type.
If no complete packed candidate beats the input, `expack` copies it unchanged.
Packing is optional: each launch pays for decoding and a second exec. Compare
both startup and real jobs, especially for programs invoked many times.

LZSS is used here because its decompressor is small enough for an executable stub while still finding repeated code, strings, alignment bytes, and zero-heavy regions in static binaries. `expack` tries multiple small decoder profiles, currently an 8 KiB history window with 3..10 byte matches, a 4 KiB history window with 3..18 byte matches, a 2 KiB history window with 3..34 byte matches, and a 1 KiB history window with 3..66 byte matches. It also tries a repeat-distance LZ variant where explicit matches establish an offset and later matches may reuse that offset with a one-byte token.

The BCJ transform replaces relative x86 branch displacements with file-position
targets. The BCJ-RIP variant also transforms selected RIP-relative loads and
address calculations. Both operate over the whole reconstructed image and the
matching decoder reverses the same byte positions. `deflate-bcj` and
`deflate-bcj-rip` emit one final dynamic Deflate block. The encoder verifies
the stream against the transformed bytes. Additional passes price literals,
lengths and distances using the previous Huffman trees, reparse, and retain
the smallest actual stream, including its tree description.

On Linux x86-64, `--all` also tries `lzma1-bcj-rip`. This uses the same
BCJ-RIP image as Deflate, then raw LZMA1 with a 1 MiB dictionary, lc=3,
lp=0, pb=0 and an end marker. The packer decodes and compares the bytes
before scoring. The runner contains its own decoder and checks the exact
stream and output lengths before reversing the transform. Neither packing
nor execution requires liblzma. The candidate competes on the complete ELF
size, not just the compressed payload.

Normal runs report input and execution-image sizes, candidate payload, stub
and complete packed sizes, the selected codec and final file size. Use `-q`
to suppress the report or `--analyze` to inspect it without writing output.
Set `NEWOS_EXPACK_TIMINGS=1` for elapsed nanoseconds per candidate and
`NEWOS_EXPACK_WORKERS=N` to limit parallelism. Parallel times can overlap.

## LINUX X86-64 POLICIES

The default policy uses reconstructed image size in **bytes**:

| Image size | Candidates |
| --- | --- |
| below 8,192 | LZREP and LZSS-BCJ wide-match |
| 8,192 to 12,999 | Also LZSS-BCJ wide-window |
| 13,000 to 21,999 | Both wide LZSS profiles with BCJ and BCJ-RIP, and both Deflate variants |
| 22,000 and above | Both Deflate variants |

`--fast` skips LZREP and RIP-transformed Deflate and uses one Deflate pass.
Default uses two passes. `--best` uses four and also tries plain BCJ Deflate,
XLZ, XLZ-BCJ and the wider LZREP search on small images. `--all` is the
experimental comparison policy; on ELF it evaluates all four LZSS profiles
with and without the transforms, both LZREP searches, both XLZ variants,
both four-pass Deflate variants and LZMA1-BCJ-RIP regardless of size. The thresholds are
heuristics, not guarantees about unseen binaries. PE and Mach-O retain
their own default and expanded candidate sets.

The executable-format layer is intentionally separate from the codec selection and packed-output writer so Mach-O and PE/COFF image backends can be added without rewriting the compression portfolio. Mach-O 64-bit executable inputs can be analyzed and compressed as exact executable images; this keeps code-signature bytes in the payload and avoids rewriting load commands. PE32+ x86-64 inputs can be analyzed with the compression portfolio. Written PE output currently supports LZSS wide-window, LZREP, and x86 branch-transform LZSS payloads inside small no-CRT Windows launchers so the result remains directly runnable.

Mach-O output writes a Mach-O executable-shaped container for an x86-64 or arm64 Mach-O input with a `__TEXT,__expack` section containing an `EXPACKM1` metadata block followed by the payload. For arm64 Mach-O inputs on Darwin, the container can execute LZREP-compressed payloads; its native runner decompresses the exact executable image to a temporary executable file and executes it with the original argument vector and environment. If the selected codec does not have an arm64 Darwin runner yet, the container falls back to a raw exact-image payload. For x86-64 Mach-O inputs, the container is still a signed layout and metadata prototype with a placeholder entry point. The container includes linker-like `__PAGEZERO`, `__TEXT`, `__LINKEDIT`, dyld, build-version, and code-signature load commands. `expack` emits a minimal ad-hoc CodeDirectory signature using SHA-256 page hashes; Apple's `codesign --verify --strict` can be used as an oracle for the generated signature. `--macho-container` remains accepted as an explicit development-mode spelling, but it is no longer required for Mach-O inputs.

PE/COFF output writes a valid PE32+ x86-64 self-extracting executable when a supported compressed payload plus its runner is smaller than the original image. This is the older whole-file Windows path: the runner imports only `KERNEL32.dll`, decodes the embedded payload to a temporary executable file, starts it with the current command line, waits for it, returns its exit code, and attempts to remove the temporary file. Cleanup is not guaranteed; interrupted or unsuccessful runs can leave `ex????????.exe` files in `%TEMP%`. Current PE runners support `lzss/wide-window`, LZREP, and `lzss-bcj/wide-window`. Their embedded templates are generated from the no-CRT source in `src/tools/expack/pe_runner_template.c`; the generator compacts the linked PE headers before writing `pe_runner_template.inc`. If the runner overhead would make the result larger, `expack` writes an exact executable copy instead.

For new project-linked Windows ARM64 binaries, prefer `linker --target=pe-arm64 --pack`. That path compresses linked sections and decodes them directly into their final process image, with no temporary executable or child process. It is linker-integrated and therefore does not pack an arbitrary already-linked PE file; the standalone `expack` backend remains useful only for the existing x86-64 whole-file format.

The compressor can spend extra CPU on optimal match selection because packed binaries are usually produced once and decompressed many times. `expack` ships the decoder that produced the smallest complete packed file, including stub overhead. It is a foundation for future stronger or selectable codecs rather than a UPX-compatible format.

## OPTIONS

| Option | Description |
| --- | --- |
| `-q`, `--quiet` | Do not print the compression-candidate report or size summary. |
| `--fast` | Prioritize packing throughput on Linux x86-64 ELF inputs. |
| `--best` | Spend more time searching for a smaller Linux x86-64 ELF result. |
| `--all` | Evaluate the expanded candidate set instead of the normal reduced portfolio. |
| `--analyze` | Report candidate sizes for `INPUT` without creating a packed executable. |
| `--macho-container` | Explicitly request Mach-O container output; this is the default for Mach-O inputs. |
| `-h`, `--help` | Show usage. |

## LIMITATIONS

- ELF output stubs currently target Linux x86-64 only
- ELF packable inputs must be ELF64 little-endian x86-64 `EXEC` or `DYN` files
- Mach-O 64-bit executable inputs support `--analyze` and default container output; arm64 containers can run LZREP-compressed payloads and use raw payloads as a fallback
- PE32+ x86-64 inputs support default runnable PE/COFF self-extracting output with `lzss/wide-window`, LZREP, and `lzss-bcj/wide-window` payloads when they are smaller than the original; otherwise the output is an exact executable copy. Additional PE decoder codecs are not implemented yet
- standalone PE output uses a temporary executable and child process; cleanup can leave files in `%TEMP%`, and ARM64 PE input is not supported. Use the in-tree linker's `--target=pe-arm64 --pack` mode when building project ARM64 objects
- the packed executable requires Linux `memfd_create` and `execveat`
- section headers and other bytes not referenced by program headers are not preserved
- load segment file offsets may be canonicalized in the reconstructed image
- this is not a UPX-compatible file format
- the experimental LZMA1 runner is only available for Linux x86-64 ELF via `--all`

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

strip, readelf, gzip, xz, project-layout
