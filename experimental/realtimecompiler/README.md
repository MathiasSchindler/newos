# ncc Live

A browser host for the actual newos C compiler. Edit one C translation unit
and compare output for **macOS AArch64**, **Linux AArch64** and **Linux
x86-64**. The compiler runs in a Web Worker. Source is not uploaded,
linked, executed or saved to disk.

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
- The two panes initially show macOS AArch64 and Linux x86-64 assembly.
  Select the target and view independently, including two views of the
  same target. Turn off **Compare** to use just the first pane.
- Auto-compile waits 140 ms after an edit. Use Compile or Ctrl/Command+Enter
  to compile immediately. Switching examples, views or targets also
  recompiles. The worker processes the visible panes serially.
- An error in one pane leaves its previous output dimmed without hiding
  successful output in the other. Click a `main.c` diagnostic to select
  the source line. Included lines map to the originating `#include`;
  columns refer to expanded text. Copy and download require current output.
- This is ncc's [C subset](../../man/1/ncc.md), not a system SDK. The
  read-only include set is `stddef.h`, `stdint.h`, `stdbool.h`, `limits.h`
  and, on AArch64, ncc's `arm_neon.h`. As in native ncc, unresolved quoted
  includes fail and unavailable angle-bracket includes are skipped.

## Assembly diff experiment

The **Diff** selector controls both assembly panes. Each compares against
its own last successful assembly, even across syntax errors. Green marks
added lines, amber marks replacements and a red gutter dash marks a deletion.
The `+ / ~ / −` counts describe the latest comparison, followed by the code
size change when available. Markers are never part of copied assembly.

- **3 seconds** (default): changes fade with elapsed time. With reduced
  motion enabled they disappear after three seconds without animating.
- **8 edits**: each subsequent source input reduces intensity by one eighth.
  A paste, undo or Tab insertion counts once; cursor movement, pauses and
  manual compilation do not count. Edits count even during debounce.
- **Off**: disable comparison. Changing the fade mode clears existing marks.

Try changing `8` to `10` and back in `unsigned f(unsigned x) { return x * 8; }`.
Pause or type spaces to compare the two modes. Unchanged lines retain their
original age as other lines move. Changing the target, view or example starts
a new history. To bound work while typing, changes needing more than 128 line
insertions/deletions start a fresh baseline and output over 65,536 characters
skips diffing and syntax highlighting.

## Views and measurements

| View | What it shows |
| --- | --- |
| Assembly | Native `-S` output, plus sizes from the integrated object writer |
| Machine code | Executable section bytes before linking, with section-relative offsets |
| Object file | ELF64 or Mach-O sections, symbols, relocation count and file bytes |
| Optimized IR | `--dump-ir` after the default optimization pipeline |
| AST | ncc's `--dump-ast` parser trace |
| Tokens | `--dump-tokens` with positions in the preprocessed stream |
| Preprocessed | `-E` output after includes and macro expansion |

Preprocessing and tokenization can succeed on incomplete C. The first
three views offer a **.o** download of the full relocatable object. Hex
previews show up to 16 KiB per dump in file byte order. AArch64 machine
code uses one four-byte instruction per row; x86-64 rows are eight-byte
groups, **not** instruction boundaries. Code size counts executable section
bytes, not headers, data, symbols or zero-fill storage. The second size is
the entire object. If integrated assembly fails, textual assembly remains
available with a diagnostic instead of a size estimate.

Times are wall-clock milliseconds per pane in the worker, including input
encoding, compilation through the selected stage and output copies. Assembly
also emits the object from the same optimized IR. Times exclude debounce,
messaging, object inspection and rendering, and are limited by browser timer
resolution. Compare like views after warm-up.

## Compiler interface and limits

The Makefile selects frontend, optimizer, backend and object writer sources
from [the compiler manifest](../../src/compiler/source_manifest.h). It excludes
the CLI and linker. The module has no imports. The wasm32 host
has 32-bit pointers and `long`; the three **output targets** remain LP64.
Bundled headers are embedded as source text. The freestanding port supplies
the wide product helper Clang uses for checked array sizes.

```js
import { createCompiler } from './compiler.mjs';
const compiler = await createCompiler(await (await fetch('./ncc.wasm')).arrayBuffer());
const source = 'int f(void) { return 42; }';
const { ok, text } = compiler.compile(source, 'linux-aarch64');
const object = compiler.compile(source, 'linux-aarch64', 'object');
const machine = compiler.explore(source, 'linux-aarch64', 'machine');
```

`compile` is synchronous and serial per instance. The optional third argument
is `assembly` (default), `preprocessed`, `tokens`, `ast`, `ir` or `object`
(WASM view IDs 0 through 5). Success returns `{ok: true, text}` or
`{ok: true, bytes}` for objects; errors return `{ok: false, text}`.
`explore` also accepts `machine` and returns display text and `elapsed`,
plus `bytes`, `codeSize` and `format` when an object is available.

The wrapper encodes UTF-8 into `ncc_input()` up to `ncc_capacity()` bytes,
calls `ncc_compile(length, target, view)` and copies `ncc_output_size()`
bytes from `ncc_output()`. Target IDs 0, 1 and 2 correspond to Linux x86-64,
Linux AArch64 and macOS AArch64 respectively. `ncc_emit_object()` replaces
the last successful assembly output with object bytes without reparsing.
Refresh raw WASM memory views after memory growth; the JS API returns copies.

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
override the native compiler. They compare assembly and object bytes with
native `ncc --strict-integrated -ffreestanding --target TARGET` (`-S` and `-c`)
for the [differential corpus](../../tests/compiler/differential.py), loop
kernels and additional data-model probes. They also verify stage dumps,
machine bytes, symbols, zero-fill sections, relocations, diagnostic locations,
zero WASM imports, bounds, macro isolation and stable linear memory across
2,000 edits after warm-up.
