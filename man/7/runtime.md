# RUNTIME

## NAME

runtime - the shared support code compiled into the project tools

## DESCRIPTION

The runtime is the portability layer that most tools sit on top of. It is not a
separately versioned library or a full libc replacement; it is a compact set of
helpers compiled directly into the tools so the same sources work in both the
hosted and freestanding builds.

## CURRENT CAPABILITIES

### Core runtime (`src/shared/runtime`)

- `memory.c` — freestanding memory primitives, bounded byte scanning
  (`rt_find_byte` returns the supplied length on a miss), size-class heap allocation,
  page-backed large allocations, checked array helpers, and arenas; see
  [memory](memory.md) for the allocator design. `memmove` handles overlapping
  shifts in the safe direction. On x86-64, GCC and Clang builds use SSE2
  with runtime selection of ERMS for bulk fills and forward copies and
  AVX2 for long comparisons and byte searches. Bounded scans never load
  past the supplied count. See [memory](memory.md) for selection rules
  and build switches.
  The generic `rt_sort` recognizes ordered and strictly descending inputs.
  Its partition scans from both ends to avoid moving keys already on the
  correct side, groups equal keys together, and falls back to heapsort at
  its depth limit. It does not guarantee stable order.
  `rt_sort_strings` orders pointers to NUL-terminated strings by unsigned
  byte value. Large unsorted arrays are grouped by the byte after their
  common prefix. For 16 to 127 names with a long shared prefix, the
  sorter verifies and skips that prefix during `rt_sort` and then restores
  the original pointers.
- `string.c` — string copying, comparison, parsing, and path joining helpers.
  `rt_unsigned_to_string` returns the number of digits written, excluding
  the terminator, so callers can append without scanning the result. It
  writes one- and two-digit numbers directly when given at least three
  bytes. A short buffer retains the least significant digits.
  The little-endian AArch64 NEON and x86-64 SSE2/AVX2 string scanners may load
  beyond a terminator within one readable 4 KiB subpage, never beyond an
  explicit count. Other targets and checked builds with address or memory
  sanitizers use scalar scans, as do memory-tagging builds on AArch64.
  `NEWOS_STRING_DISABLE_NEON` and `NEWOS_STRING_DISABLE_SSE2` select the
  scalar scanner on the corresponding architecture.
- `parse.c` — numeric parsing used by command-line tools
- `io.c` — descriptor writes, partial-write completion through `rt_write_all`,
  and text/integer output over the platform layer. Tools use `rt_write_all`
  directly for complete byte-buffer writes; record readers and buffered
  streaming remain in `tool_io.c`. `rt_write_line` submits text shorter than
  256 bytes together with its newline. This does not defer output; callers
  using `ToolOutputBuffer` must explicitly flush and check the result.
  Standalone `echo`, `printf`, raw `cat` and `wc` supply zero-initialized
  scratch storage so short calls need not touch every stack page of a
  large buffer. The shell passes per-call scratch to the same helpers.
  Fixed and growable record readers search bounded chunks for the delimiter;
  both set `reader.record_length` to the payload size in bytes, including
  embedded NULs but excluding the delimiter and final terminator. Check
  the return status and presence flag before using the length.
- `unicode_utf8.c` — UTF-8 lead-byte recognition, decoding/encoding and
  validation, UTF-16 conversion, and Latin-1/Windows-1252 transcoding.
  `rt_utf8_sequence_length` recognizes only the lead-byte shape; callers still
  use `rt_utf8_decode` to validate a sequence. `rt_windows_1252_decode` supplies
  the same byte-to-codepoint mapping to transcoding and `xmlrecode`, preserving
  the undefined Windows-1252 entries as their C1 control codepoints.
  Normalization uses stable insertion for short combining runs and stable
  counting by canonical class for long disordered runs, never across starters.
- `unicode.c` — simple folding,
  whitespace/word classification, display width, and terminal text-segment scanning;
  common ASCII text is handled by fast paths before falling back to the Unicode
  range tables

### Shared utilities (`src/shared`)

- `tool_util.*` — common CLI parsing, error reporting, path, regex, and copy/remove helpers
- `tool_fs.c` — the directory walker streams flat directories through
  `platform_directory_open`, `platform_directory_next` and
  `platform_directory_close`. Before descending it saves unread siblings
  and closes the parent. `tool_read_directory` collects a growable snapshot
  in one pass for sorting, ignore-file processing and shell globbing.
- `tool_regex.c` — prepared case-sensitive literals up to 16 bytes first
  probe a candidate directly. After a mismatch, patterns of three or more
  bytes use Two-Way search; longer patterns start with Two-Way immediately.
  Literal searches avoid setting up the general matcher's backtracking
  state. Use `tool_regex_prepare_literal` for fixed
  strings, including bytes that would otherwise be regex metacharacters.
  General case-sensitive patterns can skip to a mandatory ASCII prefix
  (up to 16 bytes, including singleton classes such as `[E]`). Optional
  starts and alternatives retain the full search. After `^`, a mandatory
  prefix is checked only at the beginning of a line, including when the
  search starts at a nonzero offset. Keep the pattern bytes
  or normalized BRE buffer alive and unchanged while using a prepared
  pattern. Prepared replacements can return the output byte count without
  the terminator. `sed` reuses address and substitution patterns across
  records; `sed` and `ed` use the returned replacement length.
  The separate byte wildcard matcher retries from the last `*` without
  recursion; `?` consumes one byte and `*` can cross `/`.
- `tool_json.c` — string, Base64, event header and field writers use
  bounded local buffers. Each call flushes before returning, so callers
  can interleave checked direct writes to the same descriptor.
- `simple_config.*` and `server_log.*` — small config parsing and escaped server logging used by daemon-style tools
- `tui.*` — terminal UI helpers used by interactive tools such as `editor` and `mail`
- `compression/` — reusable compression-adjacent primitives including CRC32,
  LZSS, zlib, and zstd support used by archive, metadata, and media tools.
  On supported x86-64 CPUs, IEEE CRC-32 folds groups of 64 bytes using
  PCLMULQDQ for inputs of at least 256 bytes. The portable table handles
  the reduction and remaining bytes. This is not CRC-32C.
- `archive_util.*` — archive-format helpers and compatibility wrappers used by
  tar and compression tools
- `hash_util.*` and `crypto/` — MD5, SHA-2, public-key, ECDSA, X25519/Ed25519,
  ChaCha20-Poly1305, AES-GCM, X.509, and protocol-specific crypto helpers;
  RSA-compatible modular exponentiation uses Montgomery arithmetic for odd
  moduli and falls back to the generic reducer otherwise. SHA-1 and SHA-256
  process complete blocks in batches. On x86-64 they check for SHA and
  SSSE3 before using SHA-NI. SHA-384 and SHA-512 compute pairs of message
  schedule words with SSE2 when available. For multiple complete blocks
  they can dispatch to AVX-512F/VL and BMI2 on x86-64 when the OS saves
  the required register state. `NEWOS_SHA512_DISABLE_AVX512` disables
  that path without disabling SSE2. The optional ARM SHA-256 path
  remains controlled by `NEWOS_CRYPTO_SHA256_ENABLE_ARM_SHA`. Use
  `NEWOS_DISABLE_SHA_NI`, `NEWOS_SHA512_DISABLE_SSE2` and
  `NEWOS_DISABLE_PCLMUL` to test the portable x86-64 fallbacks.
- `tls/` — compact TLS 1.2/1.3 client-side machinery used through the platform
  TLS interface; X.509 verification caches the loaded trust bundle and parsed
  trust anchors within a process so tools with multiple HTTPS/TLS connections
  avoid repeated CA file reads, PEM decoding, and root-certificate parsing
- `image/` — metadata probing and structural validation for common image
  containers and C2PA-related tooling; JPEG probing and validation share the
  concrete start-of-frame marker predicate
- `xml/` — reusable XML parsing, streaming, safety, and DTD support.
  DOM and stream parsing share name-byte and character/codepoint predicates;
  DTD parsing uses the same four-character XML whitespace rule, not the wider
  general ASCII whitespace predicate.
- `pdf.c` — shared PDF parsing, including top-level direct unsigned-integer
  lookup used by stream decoding and `pdfextract`; indirect references and
  nested dictionary values remain distinct from direct top-level values
- `bignum.*` — fixed-capacity arbitrary-precision arithmetic used by math-oriented tools
- `math.*` — dependency-free binary64 elementary, trigonometric, hyperbolic, rounding, and power helpers; see [math](math.md) for the supported numerical profile

### Windows ARM64 stack probing

[`src/arch/aarch64/windows/chkstk.S`](../../src/arch/aarch64/windows/chkstk.S)
provides the compiler's `__chkstk` helper without a CRT. Both the native Windows
build and the Snapdragon experiment link this object. Its COMDAT section can be
discarded when no function needs it.

Under the [Windows ARM64 ABI](https://learn.microsoft.com/en-us/cpp/build/arm64-windows-abi-conventions#stack),
the allocation size arrives in `x15`, in units of 16 bytes. The helper reads
downward from SP in 4096-byte steps and probes the remaining tail. It preserves
`x15`, SP, and all registers except the scratch registers `x16` and `x17` and
condition flags. The caller adjusts SP after the helper returns. This is a
special compiler calling convention, not an ordinary C function interface.

Probing allows Windows to commit successive guard pages; it neither allocates a
separate stack nor catches stack exhaustion. Do not replace it with a no-op or
disable probing merely to resolve a freestanding link failure. Stack protection
cookies (`-fno-stack-protector`) are independent of stack-growth probing.

Run `./tests/windows/test-arm64-stack-probe.ps1` on Windows ARM64 with Clang.
The no-CRT tests cover argument-register and SP preservation, zero/subpage/exact
page/tail sizes, 128 KiB growth on fresh threads, and a compiler-generated large
frame, with and without LTO. A test-only no-op control must fail the commitment
check. Both positive executables import only KERNEL32.

## CONTRIBUTOR BOUNDARIES

- Put genuinely reusable, libc-independent helpers here.
- If logic is only used by one command, keep it in that tool instead of growing
  the runtime unnecessarily.
- Tool-private helper modules should live under `src/tools/<tool>/`, with the
  tool's public entry point kept in `src/tools/<tool>.c`.
- Code in this layer should go through `platform.h` for OS interaction rather
  than calling libc or POSIX APIs directly.
- Match syscall argument lists to the kernel ABI, not just the public C
  prototype. For example, macOS `gettimeofday` takes an optional third
  `mach_absolute_time` pointer; the runtime passes null when that output is
  not requested.

## LIMITATIONS

- This is a focused internal support layer, not a general-purpose standard library
- There is no `FILE *`/stdio abstraction or locale database. Project concurrency is deliberately narrow and opt-in; see [threading](threading.md) for the intended task-pool, I/O-loop, and synchronization-substrate model.
- Formatting and parsing support cover the project's needs, not every libc edge case
- Terminal display width is compact rather than locale-complete: ANSI escapes,
  combining marks, wide CJK/emoji ranges, variation selectors, and emoji skin-tone
  modifiers are handled, but full grapheme-cluster shaping such as every ZWJ emoji
  family sequence remains approximate.

## SEE ALSO

man, project-layout, platform, memory, math, threading, shell, compiler
