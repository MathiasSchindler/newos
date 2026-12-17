# Benchmark suite

This directory contains host-side performance comparisons for selected newos tools against the standard utilities available on the development machine.

## Scope

The benchmarks currently cover:

- sort
- md5
- sha256
- sha512
- gzip
- bzip2
- xz when the host provides it
- Git developer hot paths: porcelain status, `ls-files -z`, diff name output,
  and the `diff --quiet` dirty-worktree fast path
- Git large-fixture hot paths via `git_large_benchmark.py`, which generates a
  deterministic local repository under `tests/tmp/benchmarks/git-large`
- Opt-in remote Git HTTPS benchmarks via `git_remote_benchmark.py`

## Usage

### Executable compression and launch overhead

`make benchmark-expack` builds the Linux x86-64 tree and runs
`bash tests/benchmarks/expack.sh`. Each run creates a new directory under
`tests/tmp/benchmarks/` containing packed trees, `packing.csv` and `launch.csv`.
Packing time is the sum of individual spawn-to-wait measurements from `time -v`,
not the duration of the benchmark script. The launch comparison rotates the
order of the raw and packed compilers. It measures `ncc --version`, a small
object compile, and compilation of the SQL tool, checking output equality.
One warmup per case is excluded; `EXPACK_RUNS` defaults to seven measured rounds.

For A/B comparisons use the **same input tree** and timer for both packers:

```sh
NEWOS_TEST_BUILD_DIR=/path/to/frozen-tree NEWOS_EXPACK=/path/to/old/expack \
  EXPACK_MODES=default bash tests/benchmarks/expack.sh
NEWOS_TEST_BUILD_DIR=/path/to/frozen-tree NEWOS_EXPACK=/path/to/new/expack \
  EXPACK_MODES='fast default best' bash tests/benchmarks/expack.sh
```

`EXPACK_MODES` can also include `all` for a slow exhaustive comparison.
`EXPACK_TIME` overrides the timer. Keep `NEWOS_EXPACK_WORKERS` fixed for
comparisons. The input tree must contain the complete `TOOLS` list and `time`.

### Optional LZMA1 research

After `make freestanding`, run `make -s benchmark-expack-lzma > lzma.csv`.
Only this host-side experiment needs liblzma headers and a linkable liblzma
for the reference encoder. It does not add any dependency to the packer or
generated programs. `experimental/expack/study.c` uses the real ELF image
builder and BCJ-RIP transform, then raw LZMA1 preset 6 with a 1 MiB dictionary
and lc=3, lp=0, pb=2. It times the reference encoder and the project's
freestanding decoder separately, checks exact bytes, and rejects truncated
input and a one-byte-short output buffer.

The CSV reports **payload only**. `size` reports the isolated decoder object
on stderr, excluding its stack workspace. Subtract the payload from the
corresponding complete `--best` size to find the break-even budget for the
entire header, decoder, inverse transform and launch code. This is a feasibility
study, not a runnable LZMA packer mode.

### Startup and linking

For warm Linux x86-64 startup and optional static link measurements:

```sh
make freestanding LINKER_REPORTS=1
STARTUP_LINK_DIR=build/freestanding-linux-x86_64 sh tests/benchmarks/startup.sh
```

This reports median elapsed microseconds (spawn through wait), minor faults
and major faults from the in-tree `time -v` over `STARTUP_RUNS` samples
(default 101) after one warmup. Omit `STARTUP_LINK_DIR` to skip link replay.
When comparing builds, vary `NEWOS_TEST_BUILD_DIR` and keep `STARTUP_TIME`
(path to the timer) and `STARTUP_LINK_DIR` (path to a reports build with
its original objects) fixed. Replay is a performance comparison, not a
correctness check. Avoid concurrent workloads when measuring.

Run the suite from the repository root with:

make benchmark

or directly with:

./tests/benchmarks/run_benchmarks.sh

For a larger Git-only fixture without depending on network clones:

```sh
python3 tests/benchmarks/git_large_benchmark.py --recreate
```

Set `NEWOS_GIT=/path/to/git` to benchmark a non-default in-tree Git binary, or
adjust fixture size with `--files`, `--dirs`, `--commits`, `--dirty-files`, and
`--untracked-files`.

For opt-in remote HTTPS checks against external servers:

```sh
NEWOS_GIT="$(pwd)/build/host-linux-x86_64/git" \
  python3 tests/benchmarks/git_remote_benchmark.py \
  --repo https://github.com/octocat/Hello-World.git \
  --scenarios clone-shallow,clone-filtered,fetch-noop-shallow
```

Remote benchmarks alternate in-tree and canonical Git runs, write CSV results to
`tests/tmp/benchmarks/git-remote/results.csv`, and record basic compatibility
metadata such as checked-out HEAD, clean status, and tracked file count. Clone
scenarios also emit post-clone local timings for `rev-parse HEAD`,
`status --short`, and `ls-files` so transport time can be separated from local
metadata costs.

Set `NEWOS_GIT_HTTP_TRACE=1` on an individual in-tree Git run to print coarse
smart-HTTP request timings to stderr. The trace reports connect/TLS, request
write, response-header wait, response-body read, total elapsed time, status, and
body bytes for each Git HTTP request; this is useful when comparing remote
benchmark ratios because the local post-clone rows are often near noise-floor
timings while HTTPS round trips dominate.

The local Git hot-path benchmark is also useful for tracking individual
metadata-path changes. The in-tree Git keeps the default cached `ls-files`
listing on a streaming index parser and buffered writer, uses metadata-only
commit tree loading for status and name/stat commit comparisons, skips HEAD
tree expansion when the index cache-tree root already matches HEAD, collapses
default status output for wholly untracked directories, avoids full untracked
subtree collection when no ignore patterns are active, and reuses cached
worktree stat data when a later diff/stat step needs the same path. Single
packed-object reads use the pack index for direct non-delta object lookup before
falling back to full pack parsing.

## Notes

- benchmark scratch data is created under tests/tmp/benchmarks
- results are comparative and best used for trend tracking
- remote Git benchmarks are opt-in because external server load, routing,
  caching, TLS setup, and rate limits add noise; use medians and repeated
  alternating runs rather than single timings
- for Git hot-path investigation, pair elapsed benchmarks with `strace -c` for
	syscall shape and `PROFILE=1`/`NEWOS_PROFILE` plus `profiler` for CPU hot paths
- `status` and worktree `diff --name-status` remain heavily shaped by per-entry
  worktree metadata checks; compare syscall counts as well as elapsed time when
  evaluating changes in this area
- some newos tools intentionally implement a smaller feature set than the system tools, so the numbers are useful as engineering guidance rather than exact product-style rankings
