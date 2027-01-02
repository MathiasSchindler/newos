# Compiler tests and benchmarks

`tests/compiler/` contains focused checks for compiler behavior that are useful
outside the normal tool-level Phase 1 suite.

## Native differential tests

Run `make test-portability` for the source-only check included in `make test`.
It flags compiler-name conditions outside the two capability headers, plus
direct host OS/CPU conditions and OS-specific includes in tools and shared C.
It does not classify target formats, runtime CPU tests or build scripts.

Run `make test-compiler-differential` on macOS arm64 or Linux x86-64 with
Python 3 and a native C compiler (`cc` by default). Set `REFERENCE_CC=clang`
or `REFERENCE_CC=gcc` to select another native reference. Set
`NEWOS_TEST_BUILD_DIR` to test a different project binary tree.

The runner compares exit status, stdout and stderr for focused and seeded C
programs. It also uses a pseudo-terminal to check that `ncc` does not
implicitly read interactive stdin or send binary objects to a terminal.
It checks the normal pipeline and disables inlining and local
constant propagation separately and together. Cases cover switch control
flow, pointer arithmetic, inlining, static initializers, `sizeof`, by-value
aggregates, mixed scalar conversions, volatile reads and narrowing. Branch
joins, calls, switch fallthrough and backedges exercise register reuse.
Pointer cases cover escaped addresses, negative indexes, nested members,
updates to pointers versus pointees, and writes through aliases.
It checks stack depths at switch joins in x86-64 and AArch64 assembly,
counts volatile reads and verifies that compatibility `-O` spellings do
not change the output. Invalid programs must produce diagnostics in both
`-fsyntax-only` and `-c` modes without creating object files.
Failures include the C input and flags. Temporary builds live in `tests/tmp`.
These checks exercise individual semantics, not a self-hosting build.

On macOS arm64, `make test-selfhost` builds the full native tool tree and
runs these checks using the self-hosted compiler and its Mach-O linker.
It also compares exit status, stdout and stderr against Clang-built newos
utilities, including AWK field access, numeric conversion and error paths.
Repeat just those comparisons with
`python3 tests/compiler/userland.py build/selfhost-macos-aarch64 build/macos-aarch64`.
To repeat just the differential checks, run
`python3 tests/compiler/differential.py build/selfhost-macos-aarch64/ncc --project-link`.
The test programs enter at `_main` and link without a C runtime. The separate
tool smoke tests use the project's startup assembly and runtime.

Run `make test-phase1 PHASE1_FILTER='tools/compiler/frontend tools/compiler/codegen tools/compiler/native'`
after a freestanding build for driver, object and native linkage coverage.
The frontend group compares piped and file-based compilation, including
byte-identical assembly and objects for all three targets. The native group
links and runs C supplied on stdin.
The codegen group also compiles with an empty assembler search path and
compares manifest output against a fresh invocation to detect stale state.
The AArch64 checks cover stack-free integer loops, scaled and updating
loads and stores, duplicate loads, unnecessary extensions and dead stores.
They distinguish repeated volatile reads from reusable loads and check that
a volatile member does not force a same-named local onto the stack. Direct
and reassembled objects must agree for atomic stores, loop kernels and
the Base64 interleaved loads, stores and table lookups. Out-of-range byte
shifts must fail with an intrinsic diagnostic. On
macOS arm64 the native suite links `ncc` and system-compiled objects in
both directions to exercise mixed binary64/integer calls, stack arguments,
small structures and indirect results. [arm64_neon.c](arm64_neon.c) checks
mixed integer/vector arguments and vector returns in both directions, plus
narrowed masks, bit counts and byte swaps. The memory oracle also runs with
inlining disabled to cover calls between vector helpers.
The macOS groups also check the object-size bound for a large zero
initializer, agreement between direct and assembled bulk operations,
cross-object callback reachability, missing symbols in dead versus live
code, and literal pooling without aliasing writable arrays. The differential
suite exercises odd aggregate tails, repeated designators overriding
nonzero values with `{0}`, and partial integer and byte templates.
The native group runs [arm64_loops.c](arm64_loops.c) with default optimizations and
`-fno-vectorize`. The host-compiled checks compare full-width arithmetic
results (including large divisors), wide sums, overlapping byte transforms,
backward signed loads, nonzero starting indexes, zero trips and early returns.
Delimiter scans, classification and byte stores also run against inputs
ending at a protected page boundary.
The independent [memory oracle](arm64_memory.c) checks the ncc-built runtime
with unaligned offsets, partial words, overlapping moves, sentinel bytes,
byte-search results and comparison order.

## Generated utility performance

On macOS arm64 run `make benchmark-generated-code` on an otherwise idle
machine. It builds both tool trees, runs the utility comparisons, and writes
two reports under `build/selfhost-macos-aarch64/`:

- `generated-code.csv` records wall time in microseconds, including process
  startup and exit, for seven randomized pairs per workload. One untimed
  output comparison precedes each workload. Timed stdout goes to `/dev/null`;
  nonzero status or unexpected stderr fails the benchmark. Each invocation
  has a 30-second timeout.
- `instructions.csv` records signed file bytes, `__text` bytes and static
  ARM64 instruction counts per executable and compiler. The selected patterns
  are single-register 16-byte pushes/pops, unsigned-offset 64-bit SP loads,
  immediate SP additions, direct calls and word extensions. They are not
  dynamic execution counts. The `rg` symlink is excluded.

To change the sample count without rebuilding, run
`python3 tests/compiler/userland.py build/selfhost-macos-aarch64 build/macos-aarch64 --benchmark --rounds 11`.
Compare medians for the same workload. The reference is the project's
Clang-built freestanding tree, not the macOS system utilities. These
measurements include differences in runtime code and enabled fast paths.

## Self-hosted executable size

On macOS arm64, run `make benchmark-compiler-size`. This performs the
three-stage bootstrap and utility smoke tests and writes `sizes.csv` in
the self-host build directory (normally `build/selfhost-macos-aarch64`).
Save a copy before changing the compiler to compare revisions by `name`.
The report counts each linked executable once, excluding the `rg` alias.
It measures the project-linked `ncc` tree, not the Clang bootstrap.

All sizes are bytes. Two views of the same signed file reconcile as follows:

- `file = text + const + cstring + data + headers + file_padding + rebase + signature`
- `text + const + cstring + data = tool + runtime + startup + support + section_padding`

The first view reads Mach-O load commands. The second uses the final linker
map: `tool` covers command sources and, for `ncc`, compiler sources;
`runtime` covers the common runtime inputs, `startup` the entry assembly,
and `support` remaining tool-specific dependencies. Shared bytes are charged
to the retained copy. `section_padding` is linker-inserted alignment within
the file-backed sections; `file_padding` includes page and signature gaps.
`bss` is virtual zero-fill, not file content. `relocations` counts retained
input relocation records. `discarded_text` and `folded_bytes` measure removed
code before final alignment, not additional bytes to subtract from `file`.
Check `text` even when page rounding leaves `file` unchanged.

## Compiler throughput

Save a baseline executable before rebuilding. From the repository root, run
the paired benchmark on an otherwise idle machine, for example:

```sh
python3 tests/compiler/throughput.py /path/to/previous/ncc build/macos-aarch64/ncc --rounds 9 > timings.csv
```

Both compilers must support `--time`, `--strict-integrated` and object
manifests. They compile the same sources in randomized pairs. One warm-up
round is excluded. Compare median `wall_us` by case and mode; it includes
process launch and exit. The other columns come from `ncc --time` and sum
per-unit times for the 16-tool workloads. Syntax-only skips optimization.
The runner checks that unused prototypes do not change the object and
that each compiler produces identical objects in batch and separate builds.
The synthetic benchmarks below instead time the programs `ncc` generates.

## Synthetic benchmarks

Run the compiler code-quality benchmark suite from the repository root with:

```sh
make compiler-benchmark
```

or directly with:

```sh
./tests/compiler/run_compiler_benchmarks.sh
```

The runner builds every `tests/compiler/benchmarks/*.c` case with the host C
compiler and with `ncc`, then reports executable size, generated assembly line
count, average runtime, and the ncc/gcc runtime ratio. Runtime measurement uses
the in-tree `time` tool when available. Results are informational and intended
for trend tracking while improving ncc code generation.
