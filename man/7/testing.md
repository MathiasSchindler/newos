# TESTING

## NAME

testing - smoke-test and benchmark workflow for the project

## DESCRIPTION

The repository relies on modular shell-script validation rather than a unit-test
framework. `make test` builds the hosted binaries, runs the Phase 1 per-tool
checks plus the remaining higher-level smoke suites, builds the freestanding
Linux binaries where supported, and runs freestanding and isolated-userland
smoke suites. This is
the main correctness check contributors are expected to use before sending
changes.

## STRUCTURE

- `tests/phase1/` — primary per-tool correctness suite, grouped by tool area
- `make test-phase1` — run Phase 1 against an already built tree in place.
  For example, after `make freestanding`, use
  `make test-phase1 PHASE1_FILTER='tools/math/bc tools/text/sort_uniq'`.
  `NEWOS_TEST_BUILD_DIR` selects a different tree. This target does not
  copy, update, or relink the commands; rebuild first when sources change.
  Individual groups may still build their own test fixtures.
- `tests/run_smoke_tests.sh` — smoke runner for the higher-level integration and
  shell suites; it also includes Phase 1 unless explicitly skipped
- `tests/lib/assert.sh` — shared assertion helpers
- `tests/suites/` — remaining non-Phase-1 suites
- `tests/suites/freestanding.sh` — libc-free binary smoke checks, including a
  static-PIE shape check and an `httpd`/`wget` loopback round trip
- `make test-static-pie` — Linux x86-64 only. Builds and checks both PIE
  trees, runs the self-host, freestanding and linker optimization suites, then uses the self-built
  `ncc` and `linker` for another build with the object cache off. Compares
  every tool and object byte-for-byte. Requires host `readelf`, Bash and a
  system assembler for the assembly sources.
- `make test-selfhost` on macOS arm64 — check byte-for-byte convergence
  of two successive compiler rebuilds, build the Mac tool set, run native
  smoke tests and compare the self-hosted compiler's project-linked output
  with the native reference compiler. See [build](build.md) for prerequisites.
- `make benchmark-compiler-size` on macOS arm64 — rebuild the self-hosted
  tool tree with link maps and save a [per-executable size report](../../tests/compiler/README.md#self-hosted-executable-size)
  to `build/selfhost-macos-aarch64/sizes.csv`
- `make benchmark-generated-code` on macOS arm64 — compare the self-hosted
  and Clang-built newos utilities, recording [wall times and instruction counts](../../tests/compiler/README.md#generated-utility-performance)
  separately from compiler throughput
- `tests/suites/userland.sh` — isolated shell-session checks run through
  `scripts/test.sh` and `scripts/run-userland.sh`
- `tests/benchmarks/` — performance comparisons against host-system tools
- [tests/runtime/](../../tests/runtime/README.md) — `make test-runtime`
  checks runtime primitives and workload results. `make benchmark-runtime`
  measures them in-process in freestanding, hosted and separate libc builds.
  See the [measured audit](../../tests/runtime/audit.md) for interpretation.
- `make benchmark-startup` — first observed and warm spawn-to-exit times
  for prebuilt commands. `make benchmark-startup-cold` separately links
  and measures a fresh freestanding probe. Both use the selected tree's `time`;
  see the [benchmark instructions](../../tests/benchmarks/README.md)
- `make -s benchmark-launch` — raw wall-clock intervals for a persistent
  freestanding launcher, external tools and resident shell batches. On
  macOS arm64, `make -s benchmark-loader` separates first launches, copies,
  relinks and suspended starts. See [launch profiling](../../tests/benchmarks/README.md#launch-profiling).
- `make benchmark-expack` — Linux x86-64 compression size, packing time and
  raw versus packed compiler workloads, with byte-for-byte object checks.
  Set `EXPACK_MODES='best all' NEWOS_EXPACK_TIMINGS=1` for the runnable
  LZMA1 comparison and per-candidate sizes and timings
- `make -s test-expack-lzma` — experimental raw LZMA1 encoder and decoder
  checks, including a no-libc `ncc` build after `make freestanding` on Linux x86-64
- `make -s benchmark-expack-lzma-native` — static PIE payload and codec
  timing study on the Linux x86-64 tool tree; no liblzma required
- `make -s benchmark-expack-lzma` — optional hosted comparison with liblzma
  preset 6 and cross-decoding in both directions; see the
  [LZMA1 benchmark instructions](../../tests/benchmarks/README.md#optional-lzma1-research)
- `tests/compiler/` — focused compiler checks and synthetic ncc-vs-gcc
  benchmark cases for code quality, size, and runtime tracking
- `python3 tests/compiler/throughput.py BEFORE AFTER` — paired warm
  [compiler throughput measurements](../../tests/compiler/README.md#compiler-throughput)
  for individual files, scaling cases and batches
- `make test-compiler-differential` — compare generated programs with a native
  reference compiler, check assembly invariants and verify rejection of
  invalid C. See [compiler tests](../../tests/compiler/README.md)
  for platform and compiler selection.
- `tests/tmp/` — scratch output and per-suite logs; safe to delete

## SUITES

- `tests/phase1/run_phase1_tests.sh` — runs the canonical per-tool correctness
  suite. `PHASE1_JOBS` selects one to eight workers. With `wait -n -p`
  support the parent starts another group as soon as one completes. Other
  shells use fixed round-robin workers. Both paths block on child completion
  instead of polling. Parallel logs and per-group statuses live in
  `tests/tmp/phase1_runner/`; logs replay in discovery order and missing
  statuses or failed groups fail the run.
- `scripts/stocktake-strace-phase1.sh` — runs existing Phase 1 groups with
  macOS project-linked trace record capture enabled, then replays the records
  through `strace -c` for stocktake reports
- `extended_tools.sh` — multi-tool workflow and integration scenarios
- `freestanding.sh` — validates representative freestanding tools from
  `build/freestanding-linux-$(TARGET_ARCH)/`
- `shell.sh` — `sh` parsing, built-ins, and script execution

Current Phase 1 coverage spans the core filesystem and text utilities plus
compiler, math, platform, archive/compression, checksum, ELF inspection,
process-state, metadata, image/C2PA, XML, daemon, service, TLS-backed network,
and basic local network/build contracts.

The `tools/platform/fontrender` group builds a focused renderer fixture for the
selected hosted or native freestanding output directory. It generates its own
TrueType data, so no installed font or external font library is required. It
checks file and borrowed-memory loading, exact raster coverage, glyph caching,
fallbacks, malformed input, and concurrent prefetch where native threads exist.
Raster memory checks cover overflowing vector growth, exact filled/hollow
coverage, scratch reuse and growth, recovery after allocation/input errors, and
bitmap ownership across arena resets and destruction.

## CONTRIBUTOR NOTES

- A failing run leaves logs under `tests/tmp/logs/<suite>.log`; start there
  rather than rerunning blindly.
- When changing a tool, extend the nearest existing Phase 1 script instead of
  creating a one-off runner.
- Reserve `extended_tools.sh` for real workflow-style tests that combine
  multiple tools.
- Phase 1 runs several per-tool scripts in parallel by default; set
  `PHASE1_JOBS=1` when debugging a single failure in strict serial order.
- Use `make stocktake-strace-phase1` to reuse Phase 1 scenarios as a syscall
  census on macOS project-linked tools. Pass `PHASE1_FILTER=tools/text/grep` for
  a focused group. Reports are written under
  `tests/tmp/strace-phase1-stocktake/`. `groups.tsv` includes both traced
  `status` and untraced `baseline_status` for failed groups, so baseline Phase 1
  failures stay visible without making the stocktake target fail. The runner
  defaults to a non-I/O capture filter (`open`, `close`, `stat`, and path
  operations) so exact output tests are not perturbed by tracing every `read`
  and `write`; set `NEWOS_STRACE_STOCKTAKE_FILTER=all` for a focused
  full-capture pass. See `man/7/strace.md` for recommended interpretation and
  optimization workflows.
- Benchmarks are informational; smoke tests are the main regression gate. Use
  `make compiler-benchmark` for synthetic compiler code-quality comparisons.
- `make test` validates both the hosted path and a representative freestanding
  path on Linux. Running `make freestanding` alone is still useful when you
  only need to check the target build.

## PERFORMANCE CHECKS

For speed work, compare both hosted and freestanding binaries against the same
fixtures, and keep the freestanding size goal visible throughout the pass. On
macOS, compact project-linked binaries are rounded in coarse pages, so an
unchanged final file size does not prove a change is size-free; also review the
source-level code and data added by the optimization.

Recent size-conscious wins came from:

- batching output with `ToolOutputBuffer` in tools that write many small fields
  or records, such as `sed` and `xmlmin`
- adding narrow fast paths for common cases, such as plain literal regex search,
  ASCII case-insensitive literal matching, and simple `.`-wildcard patterns
- increasing streaming buffers to 16 KiB where stack use remains acceptable for
  the tool, such as raw text and byte-formatting filters
- using compact middle-ground tables only when they replace much slower loops,
  such as the 16-entry CRC32 nibble table used by compression-related tools

Avoid broad speedups that trade a large table or a much bigger generic runtime
for a narrow benchmark result. Prefer benchmarked tool-local changes first, then
promote helpers to `src/shared/` only when several tools use the same pattern.

## HOSTED VS FREESTANDING VALIDATION

The hosted test path is the broadest behavior check because it is fast and
exercises most user-visible behavior. The freestanding suite is intentionally
smaller, but it verifies that representative tools still run with the raw-Linux
backend, direct syscalls, static PIE linking, the freestanding stack-guard
startup path, and any stack-protector instrumentation enabled for the build.

A good rule of thumb is:

- tool behavior change: run `make test`
- low-level runtime or platform change: run `make test`
- compiler or startup-path change: run `make test` and inspect the
  compiler-related Phase 1 coverage

## LIMITATIONS

- Tests are black-box shell scripts, so fine-grained unit isolation is limited
- Benchmarks assume the host system provides comparable reference tools

## SEE ALSO

man, project-layout, build, shell, compiler
