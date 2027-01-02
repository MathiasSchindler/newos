# NCC

## NAME

ncc - self-hosting C compiler for the project toolchain

## SYNOPSIS

```
ncc [OPTIONS] FILE...
ncc [OPTIONS] [-c|-S|-fsyntax-only] --compile-manifest FILE
```

## DESCRIPTION

`ncc` is the repository compiler used to build and evolve the toolchain itself.
It can preprocess, inspect compiler stages, emit assembly or objects, and on
supported host targets produce a runnable executable. The focus remains the
project's own codebase and self-hosting workflows rather than full GCC/Clang
compatibility.

The compiler is structured so the lexer, parser, semantic analysis, and IR stay
target-neutral while target-specific ABI, symbol-format, and object-format
choices are isolated in the backend and target-description layers under
`src/compiler`.

## CURRENT CAPABILITIES

- preprocessing with `-E` and additional include or define options
- token, AST, and IR dumps for compiler debugging
- assembly output with `-S` and object output with `-c`. All three targets
  have integrated instruction encoders. ELF targets support per-function
  and per-data sections; Darwin enables Mach-O subsections via symbols
  by default
- default executable output on supported targets when linking succeeds
- opt-in `-flto` multi-source linking that combines eligible C inputs into one
  optimized ncc IR object before the final link, renaming file-scope `static`
  symbols per translation unit and falling back to normal per-file objects when
  separate translation-unit rules require it
- target selection for `linux-x86_64`, `linux-aarch64`, and `macos-aarch64`
- target-specific ABI and object-format details are routed through explicit
  compiler target descriptors instead of being hard-coded across the frontend
- a platform-neutral IR pass folds pure integer expressions, same-value integer
  comparisons, common identity and short-circuit logical operations, some
  side-effect-free same-arm conditional expressions, and trims obviously
  constant control-flow before backend emission
- common warning-style compatibility flags such as `-Wall`, `-Wextra`, and
  `-Wno-pedantic` are accepted so existing project make rules keep working
- the frontend accepts common translation-unit forms used by portable C sources,
  including empty external declarations
- known prototypes are checked for argument count and conflicting declarations.
  The frontend diagnoses invalid assignment targets, duplicate switch labels,
  misplaced `break` and `continue`, and missing values in non-void returns
- file-scope and local static initializers support integer constant expressions,
  binary64 literals, strings, symbol addresses with constant offsets, and
  designated array and structure elements
- parenthesized integer constant expressions in array bounds preserve grouping;
  `{0}` clears an entire local array, including arrays of structures or unions

## OPTIONS

`ncc` uses one optimized pipeline by default. `-O0`, `-O2`, `-Os` and
other `-O` spellings are accepted for build compatibility; they do not
select a different pipeline. To diagnose a suspected miscompilation, disable
an individual pass and compare `--dump-ir` or the executable's result.

- `-fno-inline` — disable IR call inlining and pruning of unused static helpers
- `-fno-constant-propagation` — stop tracking local constant values and
  removing their dead stores; literal folding and other simplifications
  remain active
- `-fno-vectorize` — disable automatic AArch64 NEON lowering and select
  portable newos runtime paths for diagnosis. Explicit intrinsics from the
  [supported integer subset](../7/compiler.md) still request vector instructions.
- `-fsyntax-only` — check the frontend without optimizing or generating code
  when no IR or code output is requested
- `-E`, `--preprocess` — stop after preprocessing and write preprocessed output
- `-S`, `--emit-asm` — compile to assembly output
- `-c` — compile to object file without linking
- `-ffunction-sections`, `-fdata-sections` — preserve separate functions
  or data for dead stripping. On Darwin either enables the single Mach-O
  subsections flag. Use `-fno-function-sections -fno-data-sections` to
  produce an indivisible object
- `--compile-manifest FILE` — compile a stream of translation units; `-`
  reads the manifest from standard input. Object mode is the default.
  For `-c` and `-S`, give an input path and output path per line, separated
  by a tab or spaces. With `-fsyntax-only`, give just an input path per line.
  Blank lines and lines beginning with `#` are ignored. Do not combine a
  manifest with positional inputs, `-o`, preprocessing or dump modes.
  Processing stops at the first error; earlier outputs are retained.
- `--time`, `-ftime-report` — report preprocessing, parsing, optimization,
  output and total compiler time in microseconds on stderr for each C input
- `-o FILE` — write output to FILE
- `-I DIR` — add an include search directory
- `-DNAME[=VALUE]` — define a preprocessor macro
- `--dump-tokens`, `--dump-ast`, `--dump-ir` — print intermediate compiler
  stages for inspection
- `--target TARGET` — choose a backend target
- `--strict-integrated` — prohibit external assembly, host linking and
  external LTO prelinking, including during manifest compilation. This
  option does not supply a startup object or runtime
- `--toolchain-report` — print the number of external assembler and host
  link-driver invocations on stderr, summed across the invocation
- `-nostdlib` on macOS arm64 — link with the in-tree Mach-O linker.
  Supply the startup and project runtime objects, or use
  `-Wl,--entry=_main` for a standalone C entry that needs no runtime
- `-Wl,--gc-sections`, `-Wl,--merge-constants` — enabled by default for
  native macOS links. Keep reachable subsections and pool identical
  private literals and initializer templates. Disable independently with
  `-Wl,--no-gc-sections` and `-Wl,--no-merge-constants`
- `-Wl,--icf=safe` — enabled by default for native macOS links. Fold
  identical call-only functions with matching relocation targets. Use
  `-Wl,--icf=none` to disable folding for comparison
- `-Wl,--map=FILE` — request a native linker map as a separate `-Wl`
  argument. The Mach-O map includes per-object contributions, relocation
  count, discarded code and folding savings
- `-nostdlib -static -Wl,--static-pie` — request a relocation-free static PIE
  from the native Linux ELF linker; supply a suitable `_start` object
- `-flto`, `--lto` — during executable linking, compile multiple C inputs as a
  single ncc whole-program object when it is safe to do so
- `--help` — print command usage and supported targets
- `--version` — print the compiler stage/version string

## LIMITATIONS

- preprocessing and dump modes accept one source file per invocation; executable
  linking can accept multiple C, object, archive, or assembly inputs
- `-flto` is an ncc whole-program compile experiment, not serialized IR object
  LTO; compile-only `-c -flto` still emits a normal object file, and executable
  links still fall back for cases such as local statics or ambiguous local
  shadowing of file-scope static names
- not a complete ISO C implementation; the supported subset is aimed at the project's own code
- bit-fields are limited to named signed and unsigned `int` fields in
  32-bit allocation units. `__int128` lowering
  covers selected integer operations and register arguments, not a complete
  wide-integer ABI or general division
- direct calls with known prototypes convert fixed scalar arguments before
  passing them. AArch64 also supports selected integer structures. Do not
  assume general interoperability for variadic calls, indirect calls,
  floating-point aggregates or the x86-64 aggregate calling convention
- hosted executable linking normally delegates to the host toolchain.
  Linux `-nostdlib -static` and macOS `-nostdlib` select in-tree linking
- the integrated assemblers accept the instruction and directive subset
  used by the backend and startup files, not general system assembler syntax
- target-specific linker-option compatibility is intentionally small; for
  Darwin targets, `-Wl,--gc-sections` is translated to Apple ld's
  `-Wl,-dead_strip` spelling when `ncc` delegates to the host linker driver
- the native ELF linker supports relocatable objects and Unix `ar` archives,
  tiny layout, section-level garbage collection, safe identical code folding,
  relocatable objects, and Unix `ar` archives, but it is still narrower than a
  system linker and does not yet implement the full relocation surface of
  clang/lld
- macOS arm64 project-linked executables have a Darwin loader entry; they
  are not loader-free ELF binaries. See `build(7)` for bootstrap requirements

## EXAMPLES

```
ncc -E -I include -DDEBUG=1 hello.c
ncc hello.c -o hello
ncc --dump-ir source.c
ncc -S source.c -o source.s
ncc -c file.c -o file.o
ncc --strict-integrated --toolchain-report -nostdlib -Wl,--entry=_main answer.c -o answer
ncc -flto main.c helper.c -o app
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

man, sh, project-layout
