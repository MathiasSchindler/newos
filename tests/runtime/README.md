# Runtime microbenchmarks

Measure the routines used by newos commands **inside the process**, separately
from command startup. See the [baseline audit](audit.md) and the
[optimization results](optimization-results.md) for worked examples.
This is an opt-in performance suite, not a timing gate.

Use the separate [startup benchmarks](../benchmarks/README.md#startup-and-linking)
to distinguish new-image launch cost from warm execution. `process.fork_wait`
does not execute a new image.

From the repository root on native Linux or Apple Silicon macOS:

```sh
make test-runtime
make benchmark-runtime
make benchmark-runtime RUNTIME_BENCH_ARGS='--rounds 9 --ms 4'
make benchmark-runtime RUNTIME_BENCH_ARGS='--filter move. --rounds 9'
make benchmark-runtime RUNTIME_BENCH_ARGS='--filter alloc.double --rounds 7 --ms 5'
```

Use the normal project build dependencies and Python 3 (standard library
only). The [driver](run.py) launches C probes, checks their output and
summarizes it. No Python executes inside a timed batch. The Make targets
build just the probes and their dependencies, not the whole userland.
Use native rather than cross targets to run the suite.

## What runs

| Engine | Binary | Purpose |
| --- | --- | --- |
| `native` | `runtimebench` in the freestanding tree | Actual project runtime, allocator, platform clock and I/O. On macOS this uses the compact Mach-O linker. On Linux it follows the freestanding C fixture rule. |
| `hosted` | `runtimebench-host` in the host tree | Same newos sources, hosted compiler flags and POSIX backend. This is **not** the system libc reference. |
| `libc` | `runtimebench-libc` in the host tree | The common probe source linked without any newos objects, so the newos memory symbols cannot replace the system ones. |

`make test-runtime` runs untimed known-answer checks and verifies matching
case IDs and sizes. A failed allocation, wrong result, invalid timer, broken
probe, timeout or inconsistent matrix fails the command. Checks include
unsigned byte order, both overlap directions, bounds around short and
misaligned spans, numeric overflow, Unicode output, sorting, record lengths
and worker reductions. The libc reference checks the same expected answers
where semantics overlap. This is not exhaustive conformance testing.

`--filter` selects a case-name prefix, not a regular expression. It skips
unselected timed batches, not all fixture setup or safety checks. Filtering
changes allocator and cache history. Compare runs with **identical filters**.
`pool.four` and `pool.sized` require platform worker support. Unsupported
worker rows are omitted, not substituted with serial results. With native
workers and a serial hosted backend the matrix is 344 native, 336 hosted
and 264 libc cases.

## Measurement protocol

- The default is seven rounds. Each round starts a fresh process per engine,
  rotating engine order. Keep other workloads idle. A multiple of three rounds
  balances positions. `--rounds` accepts 1–101; `--ms` accepts 1–100.
- [The timer](bench.c#L67) checks one warm-up, grows a repetition batch to
  at least the requested calibration duration (default 3 ms), **discards**
  calibration and times a fresh batch of that size. Actual times can deviate
  from the target. The case order inside a process is fixed.
- A volatile indirect call and a checked return value per operation keep
  repeated lookups observable. `control.call` estimates the loop/call floor;
  no overhead is subtracted. Treat differences close to that floor cautiously.
  The probes disable compiler builtin substitution. Native LTO may still
  optimize code within the operation. `process.fork_wait` deliberately
  includes one fork, immediate child exit and wait, **not** `exec`.
- Timing includes the work specified below, not input generation, CSV output,
  unrelated setup or the Python launcher. There is a 180-second timeout per
  process. Files are created in a new private directory; reads are warm.

## Results

Every timed run prints a new directory under `tests/tmp/runtime/`:

- `run.json`: start time in UTC, OS, architecture, CPU count, page size,
  binary sizes, parameters and Git HEAD when available. HEAD does not
  describe uncommitted changes. Record compiler versions and custom build
  flags alongside comparisons.
- `samples.csv`: round, engine, case, size, logical bytes per operation,
  libc pairing flag, batch repetitions and total elapsed nanoseconds.
- `summary.csv`: one row per `(case, size)`, median ns/op by engine, relative
  median absolute deviation (`100 * median(abs(x - median(x))) / median(x)`),
  native logical MiB/s and native time divided by libc time. **Above 1 means
  newos took longer**. Blanks mean not applicable. A single round cannot
  establish variability.

Use each round's `elapsed_ns / reps` as one observation. Do not compare
batch totals, average ratios across workloads or equate logical throughput
with DRAM/disk bandwidth. In particular, `/dev/null` need not copy the data.
To compare binaries outside Make, run `python3 tests/runtime/run.py NATIVE
HOSTED LIBC` with the three paths in that order and the same options.

## Workload key

[Common probes](bench.c) and [newos-specific probes](workloads.c) use fixed
inputs. `size` means bytes unless noted.

| Case family | One operation |
| --- | --- |
| `copy`, `fill`, `compare`, `scan`, `move` | Revisit a span from 0 B to 16 MiB, with 64-byte-aligned bases. `offset1` shifts the destination, second comparison operand or scan start. `first`/`last` name the mismatch or hit. `move.left1` and `right1` shift by one byte. `copy.pages4K` walks 16 MiB in 4 KiB copies; `copy.mixed` issues 256 varying copies. |
| `strlen`, `strcmp`, `strncmp`, `copy_string`, `join_path` | Length excludes the terminator. `join_path` appends `/file` to a directory of the indicated length. `scan` compares the offset returned by `rt_find_byte` with a `memchr` wrapper. |
| `alloc.pair`, `alloc.burstN`, `alloc.double` | Allocate/free with endpoint touches; N simultaneously live allocations with a byte touched per block and permuted frees; or grow from 32 B by doubling and free. `size` is request size or final capacity. These are warm measurements; they exclude first-use page provisioning. |
| `arena.64B` | Reset a retained 16 KiB-default arena and allocate `size` 64-byte objects, touching each. First allocation of backing blocks is outside the measured batch. |
| `sort` | Restore a deterministic array of `size` unsigned integers, then sort via `rt_sort` or `qsort`. Ties use eight distinct values. This is not the `sort` command's private sorter. |
| `parse`, `format`, `render` | Decimal digit count or formatted length. `strtoull` with error/end checks and `snprintf` are general-purpose references, not identical API contracts. `render` uses project formatters without system writes. |
| `utf8`, `width`, `normalize` | Validate or measure text, or produce a normalized UTF-8 key. `ordered`/`reorder` use the same multiset of two-byte combining marks with different canonical classes. |
| `regex` | One prepared search, no compilation. `shared_prefix` varies needle length in a fixed 4 KiB field of `a` bytes; only the last needle byte differs. The other sizes are subject lengths. |
| `append` | Build and release a 64 KiB byte buffer from 1-, 64- or 4,096-byte fragments, with or without reserving the full size first. |
| `record.stride` | Rewind and read 256 KiB via the growable reader, checking record lengths and termination. Stride includes newline. Stride 1 means empty records; 262,145 means one unterminated record. |
| `write`, `line` | Send 64 KiB in chunks of `size` to `/dev/null`, or emit `size` copies of a 13-byte line. Buffered versions include the final flush. The libc direct reference uses `write`. |
| `pool.serial`, `pool.four`, `pool.sized` | Reuse an initialized pool to sum `size` 256-byte blocks, including dispatch, joining and reducing the subtotals. Compare `pool.sized` (byte-aware grain) with `pool.four` (explicit grain 1) on the same four-worker pool. Width is not a guarantee all workers ran. |
| `pool.serial.heap`, `pool.four.heap`, `pool.serial.arena`, `pool.four.arena` | Allocate and check `size` 64-byte objects in batches of 64. Compare individual frees on the shared heap with resets in the worker's private arena. Each timing covers 32,768 objects, not one allocation. The arena alternative requires a shared lifetime within each batch. |

When extending the suite, give the case a stable name and size, specify the
logical byte count (zero when not meaningful), provide an independent
expected result and check side effects outside the timed loop. Put a case
in the common probe only if the host reference has comparable semantics.
