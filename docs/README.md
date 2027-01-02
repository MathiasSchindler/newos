# ncc Live

A browser host for the actual newos C compiler. Edit one C translation unit
and inspect assembly for **macOS AArch64**, **Linux AArch64** or **Linux
x86-64**, one target at a time. The compiler runs in a Web Worker. Source
is not uploaded, linked, executed or saved to disk.

## Build and open

From the repository root:

```sh
make -C experimental/realtimecompiler serve
```

Open <http://127.0.0.1:8080/>. The local HTTP server only serves static
assets. Use `make -C experimental/realtimecompiler` to build without serving.
For deployment, copy the contents of `build/` to a static HTTP(S) host that
serves JavaScript modules (`.js`, `.mjs`) and `.wasm`. Do not open the page
via `file://`: browsers restrict module workers and fetching local files.

Building needs Make, a recent Clang with `#embed` and the wasm32 backend,
and `wasm-ld` on PATH. Override `WASM_CC` to select Clang. The `serve` target
uses Python 3. No Emscripten, WASI, libc, npm packages or remote services are
required. The build copies the Git experiment's [syntax highlighter](../git/wasm/syntax.js).

## Editor

- Pick an example or a blank file. Each example keeps its draft until reload.
- Auto-compile waits 140 ms after an edit. Use Compile or Ctrl/Command+Enter
  to compile immediately. Switching the target also recompiles the source.
- A failed edit leaves the last successful assembly dimmed. The status line
  shows the diagnostic. Copy is enabled only for current output.
- This is ncc's [C subset](../../man/1/ncc.md), not a system SDK. The
  read-only include set is `stddef.h`, `stdint.h`, `stdbool.h`, `limits.h`
  and, on AArch64, ncc's `arm_neon.h`. As in native ncc, unresolved quoted
  includes fail and unavailable angle-bracket includes are skipped.

## Compiler interface and limits

The Makefile selects frontend, optimizer and assembly backend sources from
[the compiler manifest](../../src/compiler/source_manifest.h). It excludes the
CLI, object writers and linker. The module has no imports. The wasm32 host
has 32-bit pointers and `long`; the three **output targets** remain LP64.
Bundled headers are embedded as source text. The freestanding port supplies
the wide product helper Clang uses for checked array sizes.

```js
import { createCompiler } from './compiler.mjs';
const compiler = await createCompiler(await (await fetch('./ncc.wasm')).arrayBuffer());
const { ok, text } = compiler.compile('int f(void) { return 42; }', 'linux-aarch64');
```

`compile` is synchronous and serial per instance. `text` is assembly on
success or a diagnostic on failure. The wrapper encodes UTF-8 into
`ncc_input()` up to `ncc_capacity()` bytes, calls `ncc_compile(length, target)`
and copies `ncc_output_size()` bytes from `ncc_output()`. Target IDs 0, 1 and
2 correspond to Linux x86-64, Linux AArch64 and macOS AArch64 respectively.
Views must be refreshed after memory growth. Results belong to the module
until the next request.

The input limit is 1 MiB minus one byte, output is capped at 2 MiB, and
linear memory is capped at 64 MiB including an 8 MiB stack. The worker
reuses one compiler instance and recycles freed pages. After a trap or a
three-second compilation timeout, retrying starts a fresh worker.

## Verification

Build the native reference first (`make freestanding`), then run:

```sh
make -C experimental/realtimecompiler test
```

The tests need Node.js and Python 3. Set `NCC=/absolute/path/to/ncc` to
override the native compiler. They compare exact UTF-8 assembly bytes with
native `ncc --strict-integrated -ffreestanding --target TARGET -S -o - -`
for the [differential corpus](../../tests/compiler/differential.py), loop
kernels and additional data-model probes. They also verify zero WASM
imports, input bounds, error recovery, macro isolation and stable linear
memory across 2,000 edits after warm-up.
