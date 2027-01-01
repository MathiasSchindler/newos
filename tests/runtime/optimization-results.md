# Runtime optimization results

31 December 2026 · Apple M4 Max · macOS arm64 · Apple Clang 21 · 16 KiB pages

The [baseline audit](audit.md) identified eight runtime priorities. The
largest application wins were in AWK literal search, normalization of long
disordered combining sequences, formatted output and sorting in `stats`.
The gains do **not** translate to a uniform speedup across commands.

## Method

The baseline was the freestanding runtime at `79002d4` with the original
audit probes. Keep both binaries: rebuilding only the benchmark driver is
not enough to compare statically linked runtimes.

- Ran the [suite](README.md) before and after with `--rounds 6 --ms 4`.
  The final run covered 340 native, 334 hosted and 264 independent libc
  cases (5,628 measured batches). All correctness preflights passed.
- The tables below use a separate **interleaved native** comparison. Ran
  each probe with `4 ''` in a private directory, alternating which revision
  ran first in six pairs. Matched 337 cases by name, size and byte count;
  three new scheduling rows have no baseline. Each number is the median of
  six elapsed-time/iteration ratios. Calibration is excluded. No call or
  timer overhead was subtracted.
- Retained the full case order, especially for allocator comparisons. A
  filtered allocator run can inherit a very different cache state. These
  ratios are workload examples, not a weighted average of runtime use.

## In-process results

| Priority and workload | Before | After | Speedup |
| --- | ---: | ---: | ---: |
| 1. Prepared literal miss, 80 KiB | 120.74 us | 2.59 us | 46.6x |
| 1. Adversarial 256-byte near-match, 4 KiB subject | 1,291.72 us | 0.227 us | 5,702x |
| 2. Overlapping 4 KiB move right by one byte | 1,034 ns | 70.9 ns | 14.6x |
| 2. Same move left | 70.8 ns | 71.1 ns | 1.00x |
| 3. Reset and allocate 65,536 objects of 64 bytes | 19.90 ms | 0.149 ms | 133.5x |
| 3. Burst of 64 live 2,049-byte allocations | 58.97 us | 1.17 us | 50.3x |
| 3. Burst of 64 live 16 KiB allocations | 120.19 us | 1.26 us | 95.6x |
| 4. Length of 4 KiB string | 1,006 ns | 143 ns | 7.05x |
| 4. Equal 4 KiB strings, unbounded / bounded | 1,054 / 1,061 ns | 212 / 202 ns | 4.98 / 5.26x |
| 5. 1,024 short lines, direct | 1.716 ms | 0.872 ms | 1.97x |
| 5. 64 KiB in single-byte buffered writes | 266 us | 118 us | 2.24x |
| 6. Generic sort, 4,096 shuffled integers | 318 us | 163 us | 1.95x |
| 6. Same, already sorted / reverse | 320 / 295 us | 4.26 / 4.89 us | 75.0 / 60.3x |
| 6. Same, eight distinct keys | 284 us | 33.6 us | 8.45x |
| 7. Reorder 1,024 combining marks | 338 us | 18.6 us | 18.1x |

The extreme search case is `a` repeated 255 times followed by `b`, searched
in 4,096 copies of `a`. The critical-byte scan can reject that subject
without repeating the shared prefix at every position. It is not general
regex throughput: the seven-byte anchored regex took 128 vs 131 ns.
The generic sort is not the `sort` command's stable, private ordering engine.

### 8. Scheduling policy, not a change to explicit worker requests

These are **three controls in the revised build**. Each sums 256-byte
blocks with an initialized pool. The sized policy targets 16 KiB chunks,
avoiding wake/join overhead for less than two chunks.

| Total work | Serial | Four workers, explicit grain 1 | Four-worker pool, sized grain |
| --- | ---: | ---: | ---: |
| 1 KiB | 0.301 us | 8.200 us | 0.295 us |
| 16 KiB | 4.60 us | 5.93 us | 4.50 us |
| 256 KiB | 71.72 us | 31.38 us | 31.00 us |

That is 27.8x faster than requesting parallel dispatch at 1 KiB, not
27.8x faster than serial execution. `zip` and `unzip -t` also delay pool
creation. Real compression cost varies with the data and per-entry overhead.

## Commands and Phase 1

For each command, checked output and exit status before timing 11 pairs
with randomized order and stdout discarded. Times include process startup;
inputs were generated outside the timed interval. Used a controlled environment,
`LC_ALL=C` and `NEWOS_SORT_WORKERS=1`. Values are median milliseconds.

| Workload | Before | After | Speedup |
| --- | ---: | ---: | ---: |
| AWK, 256-byte near-match on 64 lines of 4,095 `a` bytes | 86.58 | 4.65 | 18.62x |
| AWK, one-byte miss on the same lines | 3.48 | 3.21 | 1.08x |
| `ed`, 32 front insertions in 16,384 lines | 6.59 | 3.95 | 1.67x |
| `sort --normalize`, 256 keys with 1,024 disordered marks each | 89.43 | 7.91 | 11.31x |
| `sort --normalize`, 17,000 mixed Latin/ASCII keys | 9.29 | 8.53 | 1.09x |
| `stats -p 50`, 65,536 sorted / shuffled integers | 15.85 / 16.74 | 4.69 / 9.47 | 3.38 / 1.77x |
| `seq 1 100000` | 236.71 | 77.66 | 3.05x |
| `seq -f 'id=%+08.2f' 1 15000` | 65.25 | 15.02 | 4.34x |
| `printenv -n`, 500 extra variables | 10.31 | 4.04 | 2.55x |
| `env`, same environment | 4.10 | 3.42 | 1.20x |
| `zip` / `unzip -t`, twelve 30-byte files | 4.21 / 3.34 | 4.16 / 2.90 | 1.01 / 1.15x |
| Shell loop, 1,000 builtin `printf` calls | 5.56 | 5.75 | 0.97x |

Ran the same 13 offline Phase 1 groups with each tree's `sh`, project-only
`PATH`, and `NEWOS_TEST_BUILD_DIR` pointing at that tree. Four alternating
pairs per worker count, including the first pair, all passed. One worker
took **3.671 vs 3.328 s**; four workers took **0.720 vs 0.735 s**.
The first serial pair was much slower on both trees (7.43 and 7.74 s).
The four-worker ranges overlapped; no overall parallel harness win is evident.
This sample covers bc, stats, awk, base64, column, cut, echo_printf, ed,
grep, paste_join, shuf, sort_uniq and tac_rev, not all of Phase 1.

## Costs and limits

- Small retained arena batches regressed: 64 objects took 39 vs 120 ns,
  256 took 138 vs 481 ns. At 1,024 objects it was 1.89 vs 1.94 us, and
  at 4,096 it was 12.8 vs 9.4 us. The cursor avoids repeated scans on
  larger batches but does not recover the old tiny single-block loop cost.
- The large cache now retains up to 128 rather than 32 mappings with the
  same 8 MiB cap. Instrumenting the allocator with 16 KiB page rounding,
  a cold burst of 64 freed 2,049-byte requests retained 512 KiB vs 1 MiB;
  for 16 KiB requests it retained 1 vs 2 MiB. These are cached mapping
  bytes, not RSS. An 8 MiB request plus header still bypasses the cache.
- An eight-byte bounded string copy took 4.47 vs 6.48 ns and an empty
  length scan 1.45 vs 1.98 ns. An 84-byte mixed normalization key took
  59.4 vs 66.0 ns. The Unicode repertoire itself was not expanded.
- Across 50 matched compact Mach-O commands the text column grew from
  821,909 to 856,043 bytes. File sizes totaled 1,204,268 vs 1,220,684
  bytes (+1.36%). Only `seq` crossed a page boundary, 16,534 to 32,950 bytes.

## Correctness checks

In addition to `make test-runtime`, 14 focused groups passed with both
freestanding and hosted tools, nine with sanitized command builds. The
hosted runtime probe passed ASan/UBSan. Native task-generation reuse and
shared helper fixtures passed. A temporary native test link rule included
the LZSS object required by the shared fixture.

Independent checks included protected-page string endpoints, 1,094,994
literal searches against `strstr`, 10,000 overlapping moves, 3,000
unaligned sorts against `qsort` and 60,000 mixed arena allocations per
native, scalar and sanitized hosted build. Checked 1,200 strings against
Unicode NFD within the supported subset, including exact and short buffers.
One- and four-worker archives with 3, 64 and 145 entries matched byte for
byte and decoded independently. Also compared substitutions, case folding,
JSON and NUL output and checked write failures. ARM64 GCC and x86-64
Linux/Windows Clang syntax checks are not execution tests on those targets.

## Linux x86-64: scans, copies and decimal parsing

1 January 2027, Ryzen 9 7900, 4 KiB pages, GCC 15.2, glibc 2.43.
Compared the same default `make benchmark-runtime` workload matrix before
and after the changes (seven rounds, 3 ms calibration, 7,497 timed batches
per run). Native probes used `-Oz` and LTO. Times are median ns/op; glibc
is the independent reference from the second run.

| Workload | Before | After | glibc | Speedup |
| --- | ---: | ---: | ---: | ---: |
| `strlen`, 4 KiB | 1517.16 | 44.04 | 16.89 | 34.45x |
| `strcmp`, equal 4 KiB | 1517.59 | 87.87 | 27.60 | 17.27x |
| `strncmp`, equal 4 KiB | 1516.85 | 74.12 | 27.10 | 20.46x |
| Byte search, unaligned 4 KiB miss | 195.76 | 38.66 | 20.89 | 5.06x |
| `memcmp`, equal 4 KiB | 181.68 | 50.23 | 26.01 | 3.62x |
| `memcmp`, second span offset by one, 4 KiB | 185.28 | 56.77 | 33.10 | 3.26x |
| `memcpy`, aligned 4 KiB | 72.04 | 47.59 | 24.70 | 1.51x |
| `memmove`, 4 KiB left by one | 71.77 | 47.66 | 30.77 | 1.51x |
| `memmove`, 4 KiB right by one | 77.89 | 46.98 | 29.89 | 1.66x |
| Parse 20 unsigned decimal digits | 54.42 | 12.95 | 20.39 | 4.20x |

SSE2 scans check the first vector before skipping groups of four. The
first-byte `strcmp` mismatch took 2.58 vs 2.77 ns; an equal eight-byte
string took 4.98 vs 3.14 ns. Not every short case improved: an eight-byte
unaligned search miss rose from 2.03 to 2.77 ns. The decimal check compares
against a constant quotient and remainder instead of dividing per digit;
it does not implement all of `strtoull`.

For production commands, compared two GCC `make freestanding` builds
without LTO, alternating order for 15 runs after checking stdout byte for
byte. Inputs were warm 16 MiB files of 64 or 4,096 byte records: `x`
padding followed by `1` and newline, with `2` instead every 1,024th row.
Times include startup, with output redirected to `/dev/null`.

| Command | 64 B records, before / after (ms) | 4 KiB records, before / after (ms) | File bytes added |
| --- | ---: | ---: | ---: |
| `awk '/Y/ {print}'` | 11.57 / 6.46 | 8.20 / 2.75 | 1,152 |
| `uniq -c` | 4.73 / 3.56 | 2.38 / 1.12 | 832 |
| `grep -F -c 2` | 3.31 / 2.72 | 3.62 / 2.64 | 1,152 |
| `wc -l` | 7.83 / 7.78 | 7.62 / 7.75 | 512 |
| `head -n 1000000` | 8.99 / 9.09 | 8.34 / 8.35 | 512 |

The shared scans did not materially improve `wc -l` or `head`. The 216
executables grew from 4,721,878 to 4,844,349 bytes (+2.59%). `true`,
`sort` and `ncc` were unchanged; `basename` grew from 1,841 to 2,495 bytes.

## Linux x86-64: partitioning and command loops

Follow-up on the same machine, compared to `e57bc22`. GCC 15.2 `-Oz`,
LTO for the native probes and the project linker without LTO for commands.
The following medians rotate the order of the original, changed and
reference binaries. They are not a comparison to the earlier Clang build.

### Sorting

Twelve rounds of the `sort.` probes at 4 ms calibration. The reference
is glibc 2.43 `qsort`. The changed partition leaves keys greater than the
pivot in place on the right and skips self-swaps on the left. This is the
shared `rt_sort`, not the `sort` command's private algorithm.

| 4,096 unsigned integers | Before (us) | After (us) | glibc (us) |
| --- | ---: | ---: | ---: |
| Shuffled | 164.38 | 104.14 | 114.01 |
| Eight distinct keys | 44.51 | 31.99 | 92.72 |
| Already sorted | 5.11 | 5.56 | 62.13 |
| Reverse | 7.23 | 7.85 | 63.52 |

There are tradeoffs for small inputs. With 32 integers the shuffled case
improved from 420 to 333 ns but the eight-key case rose from 284 to 324 ns.
Sorting 32 shared-prefix names took 904 vs 1,099 ns; at 512 names it took
12.57 vs 11.54 us.

### Commands

Hosted `gprof` showed six million copies for one million `seq` values,
including the bignum and formatting work. The new loop converts the parsed
values once, checks the remaining distance before each signed addition,
and writes digits into the output buffer. The exact decimal path remains
the reference for integer output via `-f '%.0f'`.

`wc -l` now sums SSE2 newline masks. `grep` checks both ends of short
literals before comparing their interiors and keeps filtering while
candidates are sparse. `NEWOS_WC_DISABLE_SSE2` and `NEWOS_GREP_DISABLE_SSE2`
disable the respective specializations.

| Command | Before (ms) | After (ms) | GNU (ms) | Speedup vs before |
| --- | ---: | ---: | ---: | ---: |
| `seq 1 1000000` | 441.87 | 7.33 | 5.02 | 60.3x |
| `seq 10` | 0.262 | 0.265 | 0.389 | 0.99x |
| `wc -l`, 64 B rows | 9.76 | 1.46 | 1.60 | 6.68x |
| `wc -l`, 4 KiB rows | 9.45 | 1.41 | 1.68 | 6.68x |
| `grep -Fc needle`, sparse | 7.92 | 2.14 | 5.39 | 3.70x |
| Same, every row matches | 4.49 | 3.67 | 8.47 | 1.22x |
| Same, frequent `n` prefix | 9.10 | 2.84 | 7.21 | 3.20x |
| Same, sparse 4 KiB rows | 6.84 | 2.02 | 1.76 | 3.39x |

Used `LC_ALL=C`, GNU coreutils 9.7 and GNU grep 3.12. The two `seq`
cases used 7 and 51 runs respectively, with stdout checked before timing
and redirected to `/dev/null` during timing. Counts used 21 runs on warm
16 MiB files of 64-byte rows unless noted: `x` padding, `absent` and a
newline, replacing `absent` with `needle` every 1,024th row. The frequent
prefix case uses `n` padding. Captured and checked count output **on every
run**, ignoring only leading `wc` padding in the GNU comparison. Do not
time `grep -c` with stdout sent to `/dev/null`: `strace` showed just 5
reads for GNU grep on the dense sample versus 176 with the count consumed.

The 216 static PIE files grew by 1,976 bytes in total (+0.04%). `seq`
grew by 640 bytes, `wc` by 120 and `grep` by 224. The accompanying `ncc`
fix preserves unsigned division and remainder in immediate expressions;
otherwise the compiler folded the decimal overflow cutoff to zero.

## Linux x86-64: SSE2, ERMS and AVX2 dispatch

Ryzen 9 7900, Linux x86-64, GCC 15.2 `-Oz` with LTO, glibc 2.43.
Compared `b3a0067` with three builds of the new loops on the same CPU:
SSE2 (`-DNEWOS_DISABLE_AVX2 -DNEWOS_MEMORY_DISABLE_ERMS`), SSE2 plus
ERMS (`-DNEWOS_DISABLE_AVX2`) and default runtime dispatch. The SSE2
build still uses baseline `rep stosb` for short fills. These are medians
of ten runs per binary, rotating the five binaries and running each
family separately with a 3 ms calibration target. Times exclude startup.

| 4 KiB, ns/op | Before | SSE2 | + ERMS | Default | glibc |
| --- | ---: | ---: | ---: | ---: | ---: |
| `memset`, aligned | 52.78 | 47.45 | 25.32 | 25.38 | 23.90 |
| `memcpy`, aligned | 47.99 | 47.63 | 28.58 | 28.56 | 24.42 |
| `memcpy`, destination offset one | 57.79 | 47.78 | 47.73 | 47.81 | 27.41 |
| `memmove`, left one | 47.69 | 47.65 | 29.01 | 28.78 | 30.89 |
| `memmove`, right one | 46.97 | 46.92 | 46.90 | 47.04 | 29.66 |
| `strlen` | 44.03 | 40.28 | 40.48 | 27.17 | 16.83 |
| `strcmp`, equal | 92.24 | 65.40 | 65.45 | 46.20 | 27.48 |
| `strncmp`, equal | 74.13 | 63.92 | 63.97 | 44.64 | 27.13 |
| `memcmp`, equal | 49.76 | 50.51 | 49.81 | 33.17 | 26.10 |
| Byte search, unaligned miss | 38.29 | 38.09 | 38.15 | 23.67 | 20.90 |

Bulk REP was not universally faster. In trials it was especially slow
for copies with a one-byte forward page-offset alias and for 16 MiB
fills and leftward moves. The [selection rules](../../man/7/memory.md#x86-64)
exclude those cases. A 127-byte aligned copy improved from 7.07 to
4.26 ns, but `strlen` at 127 bytes rose from 6.12 to 9.08 ns. First-byte
`strcmp` mismatches took 2.58 vs 2.97 ns. The 80-byte-stride record scan
took 4.38 vs 3.68 us per 64 KiB; entering AVX2 on the first vector miss
instead of checking a group first was slower.

For production, 15 rotating warm runs with checked output on the 16 MiB
`needle` fixtures above gave these medians for 4 KiB records:

| Command, ms | Before | No AVX2 | Default |
| --- | ---: | ---: | ---: |
| `awk '/Y/ {print}'` | 2.54 | 2.31 | 2.02 |
| `uniq -c` | 1.08 | 1.08 | 1.00 |
| `grep -Fc needle` | 1.93 | 1.93 | 2.02 |
| `wc -l` | 1.19 | 1.16 | 1.27 |

These changes do not speed up every consumer. The 216 project-linked
static PIE files totaled 4,846,325 bytes before, 4,917,235 without AVX2
and 5,022,542 with default dispatch (+3.64%). `true` and `ncc` were
unchanged; `yes` grew from 747 to 1,093 bytes and `sort` from 24,588 to
28,684 bytes. These are file sizes, not resident memory.

## Linux x86-64: small tools, checksums and process overhead

Compared with `6e8e1cb` on the same Ryzen 9 7900, GCC 15.2 `-Oz`,
project-linked static PIE, warm files and `LC_ALL=C`. There are two
different timers here. Neither subtracts process creation.

### Launch and shell controls

The same [launcher](../benchmarks/launch.c) measured both trees in
alternating batches, 200 launches per case and tree, excluding warmups.
Median wall microseconds per operation, from before fork through wait:

| Case | Before | After |
| --- | ---: | ---: |
| Fork and exit, no exec | 61.47 | 61.47 |
| `true` | 107.89 | 110.00 |
| `echo hello` | 115.79 | 114.15 |
| `printf hello` | 116.43 | 114.10 |
| `cat`, EOF | 133.57 | 113.97 |
| `wc -c`, EOF | 135.23 | 117.62 |
| Shell loop, builtin / external `true` | 10.02 / 132.54 | 10.03 / 133.78 |
| Shell loop, builtin / external `echo hello` | 10.81 / 142.05 | 10.83 / 140.03 |
| Shell loop, builtin / external `wc -l` | 11.62 / 163.37 | 11.79 / 142.89 |

Shell rows divide the entire shell launch by 16 operations. The builtin
`echo` loop and external loop both made 16 writes. `strace -f` counted
16 additional clones, execs and waits only for the external case.
Avoiding the process boundary matters more than shaving a few instructions
from `echo`. Retain normal fork semantics for pipelines and jobs.

Separate Linux `perf stat -r 51` runs reported 18 to 2 minor faults for
both `cat` and `wc` on EOF, and 5 to 2 for `echo` and `printf`. For
`echo`, user instructions fell from 315 to 305; kernel instructions
were about 88,000 vs 76,000. These are child event counts, not a split
of wall time. Standalone scratch now reserves BSS instead of probing all
pages of a stack buffer. In a 16 MiB raw `cat` run the fault count
converged again. Small timing differences are not evidence of a speedup.

### Throughput

The same newos `time` measured both versions, with byte-checked output
before timing, stdout to `/dev/null` and 15 alternating runs per version
unless noted. All times below are median milliseconds.

| Workload | Before | After |
| --- | ---: | ---: |
| `cut -f 1`, 256 KiB | 77.557 | 0.433 |
| `cut -b 1-60`, same file | 2.767 | 2.653 |
| `yes` through `head -c 1048576` | 213.44 | 2.00 |
| `yes with two words`, same consumer | 173.14 | 2.02 |
| `sha256sum`, 16 MiB | 45.450 | 7.675 |
| `gzip -c`, stored blocks, 16 MiB | 26.566 | 1.916 |
| `seq 10` | 0.236 | 0.112 |
| `seq 1000000` | 7.058 | 3.727 |
| `seq -s , 50000 -7 -50000` | 0.322 | 0.191 |

The field fixture repeats 60 `x` bytes, tab, `yz`, newline 4,096 times.
On its first 16 KiB, `cut -f 1` made one write instead of 15,616.
The `yes` comparisons use the same newos `head`, capture and verify the
whole pipeline output each time and report 11 warm runs. The 16 MiB file
repeats `first`, tab, 57 `x` bytes and newline. Checksum tests also
compared hardware and portable outputs with independent implementations.

`seq 10` used 101 runs. Its median minor faults under `time -v` went
from 82 to 7 by avoiding the bignum workspace. A separate ten-round
`format.decimal` probe (4 ms calibration) measured 1 / 2 / 5 / 10 / 20
digits at 3.00 / 3.18 / 5.40 / 6.53 / 14.41 ns before and
1.90 / 1.88 / 5.79 / 5.91 / 14.21 ns after. The consecutive range
speedup comes from incrementing decimal digits, not generic conversion.

### Size

Across 216 tools, disk bytes went from 5,022,542 to 5,009,610.
94 files shrank and 41 grew. `basename` went from 3,379 to 1,699 bytes,
`echo` 2,807 to 1,939, `printf` 9,151 to 7,711, `yes` 1,093 to 826.
The new code cost 575 bytes for `sha256sum`, 384 for `gzip`, 608 for
`seq` and 224 for `wc`. Some larger images, including `ncc`, crossed a
4 KiB file boundary. All retained separate load protections and no
interpreter, dynamic section or load-time relocations.
