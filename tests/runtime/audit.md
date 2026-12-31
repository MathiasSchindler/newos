# newos runtime performance audit

This is the original baseline. See the [measured follow-up](optimization-results.md)
for the changes to all eight priorities and their tradeoffs.

31 December 2026 · runtime revision `79002d4` · Apple M4 Max, 16 logical
CPUs, 64 GiB RAM, 16 KiB pages · macOS 27.3.1 arm64 · Apple Clang 21.0.0.

**Fix the repeated-prefix search and backward overlapping move first.**
Both have large measured penalties and identifiable application workloads.
For the broadest reach, investigate long string scans and small-write
batching. The largest isolated ratio was an allocator boundary, but it
would be misleading to apply that ratio to all allocations.

This is a baseline, not a before/after optimization claim. No runtime or
command implementation changed. [Run the suite](README.md) with:

```sh
make test-runtime
make benchmark-runtime RUNTIME_BENCH_ARGS='--rounds 9 --ms 4'
```

There were **337 native cases, 334 hosted newos cases and 264 independent
libc references**, yielding 8,415 timed batches. Each table reports medians.
The native probe used the production freestanding `-Oz`/LTO path; hosted
probes used `-O2`. The libc binary links no project objects. The median
relative MAD across native cases was 1.40%. Two exceeded 10%: four workers
on 64 blocks (15.35%) and pre-reserved 4 KiB appends (13.38%). The native
empty call cost 0.91 ns; differences of a few tenths of a nanosecond are
not a basis for changes. See [measurement details](README.md#measurement-protocol).

## 1. What matters in real commands

Source reach, calls and elapsed time answer different questions. Counting
direct call expressions in C sources and headers under `src/tools`, grouping
private modules with the public command and excluding comments and quoted
literals, found direct `rt_*` or memory calls in **199 of 214 families**.
This excludes transitive use through shared helpers. A source site can
execute millions of times or never run.

| Primitive | Tool families | Direct sites |
| --- | ---: | ---: |
| `rt_strcmp` | 170 | 2,562 |
| `rt_write_cstr` | 137 | 2,726 |
| `rt_write_char` | 118 | 1,093 |
| `rt_write_line` | 114 | 1,045 |
| `rt_strlen` | 96 | 781 |
| `rt_memset` | 90 | 434 |
| `rt_write_uint` | 75 | 768 |
| `rt_copy_string` | 67 | 585 |
| `rt_write_all` | 59 | 203 |
| `memcpy` | 57 | 400 |
| `rt_parse_uint` | 39 | 88 |
| `memmove` | 22 | 46 |
| `memcmp` | 14 | 106 |
| `rt_sort` | 13 | 25 |

For a separate dynamic check, I counted entries to 24 selected runtime
and helper functions in temporary hosted builds compiled without inlining
and with Clang function instrumentation. I compared output and status with
clean freestanding binaries. **Times below are from the uninstrumented
freestanding binaries**, 11 warm runs per workload including launch, not
from the counters. The counts illustrate call patterns, not native CPU
shares. No instrumented binaries are needed for the microbenchmarks.

| Workload | Wall time (ms) | Measured evidence |
| --- | ---: | --- |
| AWK literal miss, 64 lines of 4,095 `a` bytes | 3.515 / **84.883** | 64 prepared searches in each run. Changing `/b/` to 255 `a` bytes followed by `b` raised time 24.1×. |
| `grep -F` on those same misses | 3.054 / 4.642 | No shared regex-search calls. Grep's private literal search is not representative of AWK. |
| `ed`, insert 32 lines at front / end of a 256 KiB document | **6.772** / 3.758 | 64 `memmove` calls at the front, none at the end. Front edits also adjust the line index. |
| `sort`, plain / normalized, 17,000 mixed keys, one worker | 6.014 / 7.990 | Normalized: 17,000 normalized keys, 17,000 UTF-8 decodes and 163,376 `memcmp` calls. Neither used `rt_sort`. |
| `stats -p 50`, 4,096 ordered / shuffled integers | 3.895 / 4.066 | One generic sort per run. A large primitive-level gap can be small next to parsing and launch. |
| `cmp -s`, equal 8 MiB files / difference at byte 1 | 5.203 / 3.387 | 256 vs one `memcmp` call. |
| `cat -n`, 8,192 short lines | 3.386 | 8,192 decimal conversions, 8,192 delimiter searches, only eight `rt_write_all` calls. |
| Shell loop, 1,000 builtin `printf` calls | 5.302 | 167,187 `rt_strcmp`, 22,017 `rt_malloc`, 12,011 `rt_strlen` and 1,000 `rt_write_all` calls. |
| AWK `print i`, 60,000 iterations | 4.406 | 60,000 unsigned conversions but only 66 `rt_strlen` calls. |
| `join`, 1,100 matching keys | 3.333 | 2,202 growable record reads, 3,298 `memcmp` calls and two `rt_write_all` calls. |

The count of shell comparisons does **not** imply that most compare 4 KiB
strings. Measure lengths and first-difference positions before changing the
short-string path. Conversely, [AWK](../../src/tools/awk/awk_exec.c#L300)
and [ed](../../src/tools/ed.c#L254) can expose a slow shared search even
though only three families directly call `tool_regex_search_prepared`.

## 2. Common primitives

Times are **nanoseconds per call**, including the loop and checked indirect
dispatch. Lower is better. The ratio is native time divided by libc time.

| Operation | Native | Hosted newos | libc | Ratio |
| --- | ---: | ---: | ---: | ---: |
| `strcmp`, first byte differs, 4 KiB operands | 2.53 | 1.49 | 2.51 | 1.01× |
| `strcmp`, equal, 8 B | 4.80 | 3.25 | 2.49 | 1.93× |
| `strcmp`, equal, 64 B | 20.32 | 18.90 | 3.99 | 5.09× |
| `strcmp`, equal, 4 KiB | 1,039.75 | 1,044.19 | 81.69 | **12.73×** |
| `strncmp`, equal, 4 KiB | 1,055.10 | 1,044.19 | 84.68 | 12.46× |
| `strlen`, 64 B | 17.29 | 17.00 | 2.26 | 7.66× |
| `strlen`, 4 KiB | 972.01 | 971.07 | 74.38 | **13.07×** |
| `memcpy`, aligned, 64 B | 3.21 | 2.52 | 2.00 | 1.61× |
| `memcpy`, aligned, 4 KiB | 70.20 | 70.73 | 38.43 | 1.83× |
| `memcpy`, destination +1, 4 KiB | 70.08 | 70.21 | 38.77 | 1.81× |
| `memset`, 4 KiB | 63.51 | 63.67 | 32.26 | 1.97× |
| `memcmp`, equal, 4 KiB | 166.70 | 138.67 | 82.18 | 2.03× |
| `memcmp`, first byte differs, 4 KiB | 2.93 | 1.98 | 1.76 | 1.67× |
| `rt_find_byte` / `memchr`, unaligned 4 KiB miss | 158.68 | 157.17 | 82.17 | 1.93× |
| `memmove`, 4 KiB left by one byte | 70.79 | 69.69 | 38.35 | 1.85× |
| `memmove`, 4 KiB right by one byte | **1,004.90** | 521.85 | 38.51 | **26.10×** |

The [string routines](../../src/shared/runtime/string.c#L5) scan a byte at a
time. First reuse known lengths; then trial bounded word/vector scans where
the accessible extent is known. Do not read past a terminator into an
unmapped page. Preserve unsigned ordering and early exits.

The [backward move](../../src/shared/runtime/memory.c#L308) copies one volatile
byte at a time. At 4 KiB this is **14.2×** the leftward time. At 16 MiB it
took **4.108 ms** vs 0.261 ms for libc. Test backward blocks with loads
before overlapping stores, especially shifts of 1, 7, 8, 15 and 16 bytes.
[Editor range insertion](../../src/tools/ed.c#L76) and
[Git index insertion](../../src/tools/git/index_commands.c#L242) are
concrete consumers.

Do not assume alignment is always decisive. A 256-copy mix (44,856 logical
bytes) took 1.797 µs vs 1.258 µs for libc. An aligned 16 MiB copy took
327.516 µs vs 211.438 µs; 4 KiB chunks over the same region took 330.308 µs
vs 212.438 µs. These are repeated, pre-touched buffers, not cold DRAM tests.

### Operations to leave alone for now

- Five-digit decimal parsing: **3.05 ns** vs 9.72 ns for checked `strtoull`.
  At 20 digits: 11.38 vs 21.38 ns. Overflow and a bad final character were
  also checked.
- Five-digit rendering: **5.30 ns** vs 27.10 ns for `snprintf`; at 20 digits:
  9.24 vs 34.10 ns. The dedicated functions have narrower contracts.
- A warm allocate/touch/free pair at 64 B: **9.82 ns** vs 13.73 ns. Do not
  replace the whole allocator based on the large-block cases below.

## 3. Less frequent, expensive cases

### Allocation depends on size, concurrency of lifetimes and history

Each burst holds all blocks before freeing in permuted order. Figures are
**microseconds per entire burst**, not per allocation. Each block is touched,
not filled. This is a single-threaded test.

| Request | Live blocks | Native | libc |
| --- | ---: | ---: | ---: |
| 64 B | 64 | 0.584 | 0.806 |
| 2,048 B | 64 | 0.665 | 0.931 |
| 2,049 B | 31 | 3.155 | 0.478 |
| 2,049 B | 32 | 3.515 | 0.494 |
| 2,049 B | 33 | 5.226 | 0.510 |
| 2,049 B | 64 | **56.215** | 1.222 |
| 16 KiB | 64 | **115.634** | 1.282 |

One extra byte raised the 64-block cost **84.5×**. The same transition for
one live block was only 10.96 to 12.96 **ns**. The last
[small class](../../src/shared/runtime/memory.c#L70) is 2,048 bytes.
Larger allocations search a [best-fit list](../../src/shared/runtime/memory.c#L169)
under the allocator lock. Only [32 mappings or 8 MiB](../../src/shared/runtime/memory.c#L35)
are cached. A 64-block cycle exceeds the count cap. Check additional
mid-size classes and indexed or exact-fit reuse before increasing either cap.
Measure retained memory and lock hold time as well as latency.

The byte limit matters too. A single 8 MiB minus 64 B request took
**13.13 ns** vs **5.650 µs** at exactly 8 MiB. The allocator adds a header
and rounds to pages: the latter mapping no longer fits. This is about
mapping reuse, **not** the time to initialize 8 MiB of user data.

I repeated the following as separate processes with `--rounds 7 --ms 5`:

| Native case | Full matrix | Matching `--filter` only |
| --- | ---: | ---: |
| `alloc.pair`, 16 KiB | 200.43 ns | 12.73 ns |
| `alloc.pair`, 8 MiB | 5.650 µs | 5.728 µs |
| `alloc.burst`, 64 × 2,049 B | 56.215 µs | 55.086 µs |
| `alloc.double`, 32 B to 1 MiB | **0.167 µs** | **20.513 µs** |

The doubling case was **123× slower in isolation**. In the full sequence
a large reusable mapping can serve a small request and then
[grow in place](../../src/shared/runtime/memory.c#L396). Without that history,
crossing capacity can require allocation and copying. Report both states;
do not treat the full-sweep number as a general `realloc` cost.

### Arena reuse can get slower as more blocks are retained

| 64-byte objects per reset/refill | Native time | ns/object |
| ---: | ---: | ---: |
| 1,024 | 1.801 µs | 1.76 |
| 4,096 | 12.631 µs | 3.08 |
| 16,384 | 624.643 µs | 38.13 |
| 65,536 | 20.615 ms | 314.56 |

Quadrupling the largest batch raised time **33×**. [Reset](../../src/shared/runtime/memory.c#L466)
clears every block, then [allocation](../../src/shared/runtime/memory.c#L506)
starts at the head each time. Once early blocks fill, later requests repeatedly
walk past them. Trial a current-block cursor reset with the arena, preserving
reuse for irregular large allocations. Shell and AWK parsers use arenas,
but the 65,536-object case is a stress workload, not a typical command.

### Generic ordering and text processing

| Native workload | Result | Interpretation |
| --- | ---: | --- |
| 4,096 shuffled integers | 308.51 µs vs libc 117.94 µs | Generic heap sort, including identical fixture restore. |
| Same, already ordered | 311.45 µs vs 8.15 µs | **38.2×** libc; test a monotonicity check before heap construction. |
| Same, eight distinct values | 274.89 µs vs 20.58 µs | Frequent ties; test a duplicate-aware alternative. |
| UTF-8 validation, 4 KiB ASCII / four-byte characters | 10.071 / 5.051 µs | ASCII executes four times as many decoder calls per byte volume. Trial skipping ASCII runs. |
| Normalized mixed 84-byte key | 58.18 ns | Retain the ASCII-span path. |
| 1,024 combining marks, ordered / reversed classes | 14.783 / **330.063 µs** | Same multiset, **22.3×** ordering penalty. |
| Prepared miss in 4 KiB of `a`, 4 / 32 / 256-byte common-prefix needles | 28.174 / 187.891 / **1,287.490 µs** | Every candidate can repeat the same prefix comparison. |

[Generic `rt_sort`](../../src/shared/runtime/memory.c#L559) is used by
[stats](../../src/tools/stats.c#L210), not by the command's
[private sorting engine](../../src/tools/sort.c#L722). The ratio against
`qsort` does not predict a comparable speedup for `sort`.

[Combining-mark insertion](../../src/shared/runtime/unicode_utf8.c#L601)
shifts prior marks while comparing classes. For long runs, consider stable
class grouping with the existing small-run path retained. For the
[literal regex path](../../src/shared/tool_regex.c#L64), precompute search
metadata once and bound repeated comparisons for long shared prefixes.
Keep case folding, match positions and capture behavior intact.

## 4. I/O and scheduling: avoid work before tuning instructions

| Batch | Direct | Buffered |
| --- | ---: | ---: |
| 64 KiB supplied in single bytes | 55.239 ms | 0.263 ms |
| 64 KiB in 16-byte pieces | 3.455 ms | 20.726 µs |
| 64 KiB in 4 KiB pieces | 13.449 µs | 5.087 µs |
| 64 KiB in one call | 0.843 µs | 0.858 µs |
| 1,024 × 13-byte lines | 1.753 ms | 10.810 µs |

`/dev/null` isolates call overhead, not disk performance. Raw libc `write`
was within about 2% of the direct native cases. [Writing a line](../../src/shared/runtime/io.c#L23)
currently separates text and newline. Prefer explicit caller-side batching
when latency permits, not global buffering that could hide interactive
output or postpone errors. The [buffered path](../../src/shared/tool_io.c#L74)
already bypasses large requests.

- Building 64 KiB one byte at a time took 271 µs whether pre-reserved or
  growing. With 64-byte fragments it took 4.62–4.81 µs. Reducing calls was
  more effective than reserving alone.
- Reading the same 256 KiB through the [record reader](../../src/shared/tool_io.c#L123)
  took 1.463 ms for empty lines, 64.58 µs at stride 80 and
  29.47–30.31 µs at strides 16,383–16,385. There was no large boundary
  penalty here. A single unterminated record took 29.84 µs.
- A warmed four-worker pool took **8.31 µs** vs **0.29 µs** serial for
  1 KiB of reductions. At 256 KiB it took **31.49 vs 71.47 µs**. The
  16 KiB parallel result was noisy. Decide parallelism by work per chunk,
  not by item count alone; these are not universal crossover thresholds.
- A fork, immediate exit and wait took 107 µs native vs 668 µs in the libc
  control. This crosses process and platform boundaries; it is neither an
  executable startup measurement nor a portable fork speedup.

## 5. End-to-end and size constraints

A clean compact build of 45 representative binaries produced **1,088,766
file bytes**, with **743,257 bytes** of text, constants and string sections
in the linker maps. The distribution was 29 × 16,534 B, 12 × 32,950 B,
3 × 49,366 B and 1 × 65,782 B. BSS is not file payload. All 45 maps
retained the four memory primitives; 44 retained `rt_strlen`, 38 retained
`rt_strcmp`. A symbol's presence is not a call count, and inlining can
remove its name. `printf` already has 14,810 bytes of text/constants;
`join` has 15,672 bytes and occupies the next file-size class. Recheck
the entire set before accepting larger tables or extra dispatch code.

The measured set was `true cat cmp tr grep sort sh awk wc bc printf base64
dirname basename pwd echo join paste ed column shuf rev stats cut tac uniq
comm od hexdump timeout sleep rm mkdir find ls sed tail head env cp mv diff
test [ which`. It was built with `make freestanding` using a temporary
`MACOS_BUILD_DIR`, `MACOS_MAP_DIR` and that `MACOS_FREESTANDING_TOOLS` list.

The same binaries ran a newos-only Phase 1 slice with `LC_ALL=C`:
`math/bc`, `math/stats` and `text/{awk,base64,column,cut,echo_printf,ed,grep,
paste_join,shuf,sort_uniq,tac_rev}`. All 13 groups passed in each run,
without skips. One-worker wall seconds: 3.100, 2.878, 3.182 (median
**3.100**); four workers: 0.755, 0.739, 0.706 (median **0.739**).
This is a baseline for future changes, not the full suite.

## Suggested first experiments

1. Bound repeated literal-prefix comparisons in the shared regex engine;
   verify the AWK case as well as short successful searches.
2. Add a backward block move and check editor insertions, tiny overlaps
   and final linked sizes. Keep architecture-specific code behind the
   project's platform/architecture boundary.
3. Address arena rescans and large-block reuse separately. Repeat both
   isolated and full allocation sweeps and measure footprint.
4. Optimize long string scans without penalizing early mismatches. Batch
   output at measured high-call sites, with explicit flush/error checks.
5. Evaluate adaptive generic sorting, long combining sequences and task
   granularity against the actual consumers, not just worst-case ratios.
