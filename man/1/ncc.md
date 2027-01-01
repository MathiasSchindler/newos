# NCC

## NAME

ncc - self-hosting C compiler for the project toolchain

## SYNOPSIS

```
ncc [OPTIONS] FILE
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
- assembly output with `-S` and object output with `-c`. For C inputs,
  both AArch64 targets encode instructions and relocations in-process,
  without writing temporary assembly or invoking a host assembler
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

## OPTIONS

`ncc` uses one optimized pipeline by default. `-O0`, `-O2`, `-Os` and
other `-O` spellings are accepted for build compatibility; they do not
select a different pipeline. To diagnose a suspected miscompilation, disable
an individual pass and compare `--dump-ir` or the executable's result.

- `-fno-inline` — disable IR call inlining and pruning of unused static helpers
- `-fno-constant-propagation` — stop tracking local constant values and
  removing their dead stores; literal folding and other simplifications
  remain active
- `-fsyntax-only` — check the frontend without optimizing or generating code
  when no IR or code output is requested
- `-E`, `--preprocess` — stop after preprocessing and write preprocessed output
- `-S`, `--emit-asm` — compile to assembly output
- `-c` — compile to object file without linking
- `-o FILE` — write output to FILE
- `-I DIR` — add an include search directory
- `-DNAME[=VALUE]` — define a preprocessor macro
- `--dump-tokens`, `--dump-ast`, `--dump-ir` — print intermediate compiler
  stages for inspection
- `--target TARGET` — choose a backend target
- `-nostdlib -static -Wl,--static-pie` — request a relocation-free static PIE
  from the native Linux x86-64 linker; supply a suitable `_start` object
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
- final executable linking usually delegates to the host toolchain, but Linux
  x86-64 `-nostdlib -static` builds can use the in-tree native ELF linker
- target-specific linker-option compatibility is intentionally small; for
  Darwin targets, `-Wl,--gc-sections` is translated to Apple ld's
  `-Wl,-dead_strip` spelling when `ncc` delegates to the host linker driver
- the native ELF linker supports relocatable objects and Unix `ar` archives,
  tiny layout, section-level garbage collection, safe identical code folding,
  relocatable objects, and Unix `ar` archives, but it is still narrower than a
  system linker and does not yet implement the full relocation surface of
  clang/lld
- Linux AArch64 produces relocatable ELF64 objects. The in-tree linker does
  not yet link Linux AArch64 executables. Its object writer uses standard
  text, data and BSS sections, not separate ELF sections per symbol
- macOS/AArch64 hosted self-builds are progressing with native object and
  executable validation, but some real-world sources may still expose unsupported
  C constructs or backend gaps

## EXAMPLES

```
ncc -E -I include -DDEBUG=1 hello.c
ncc hello.c -o hello
ncc --dump-ir source.c
ncc -S source.c -o source.s
ncc -c file.c -o file.o
ncc -flto main.c helper.c -o app
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

man, sh, project-layout
