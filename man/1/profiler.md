# PROFILER

## NAME

profiler - summarize instrumentation profiler traces

## SYNOPSIS

```
profiler [-m SYMBOLS] [-n COUNT] [--sort self|total|calls|addr] [--min-self-ms N] [--min-total-ms N] [--max-events N] [--thread-summary] [--write-call-graph-profile FILE] [--write-startup-order FILE] [--csv] TRACE
profiler --help-instrumentation
```

## DESCRIPTION

`profiler` is the project-native post-processing tool for a small, useful-enough
instrumentation profiler. It is intentionally narrower than `gprof`: it reads a
function enter/exit trace, reconstructs call stacks, and reports call counts,
self time, total time, average time, and the hottest functions. Trace lines may
include a thread id; when they do, `profiler` keeps a separate stack per thread
so interleaved worker traces can be summarized without corrupting attribution.

The profiler accepts GCC and Clang function instrumentation. The native Windows
builder uses Clang; Linux and macOS builds can use either compiler:

```
gcc   -finstrument-functions -fno-omit-frame-pointer -g -O2 ...
clang -finstrument-functions -fno-omit-frame-pointer -g -O2 ...
```

The project build can add these hooks for Linux freestanding builds and for the
macOS/aarch64 project-linked `make freestanding` path:

```
make freestanding PROFILE=1 LINKER_REPORTS=1
NEWOS_PROFILE=cat.nprof build/freestanding-linux-x86_64/cat README.md >/dev/null
build/freestanding-linux-x86_64/profiler \
  -m build/freestanding-linux-x86_64/.maps/cat.map cat.nprof
build/freestanding-linux-x86_64/profiler \
  -m build/freestanding-linux-x86_64/.maps/cat.map \
  --write-call-graph-profile cat.cgprofile cat.nprof
```

On native Windows, the no-CRT PowerShell builder offers an isolated profiled
tree. Set `NEWOS_PROFILE` before running the profiled executable; the
`profile-windows/normal/profiler.exe` build can summarize its thread-aware trace:

```
.\tests\windows\build-windows-freestanding.ps1 -Profile -Tools profiler,sort,linker
$env:NEWOS_SORT_WORKERS = '8'
$env:NEWOS_PROFILE = 'tests/tmp/sort.nprof'
$env:NEWOS_PROFILE_MAX_EVENTS = '250000'
.\build\profile-windows\normal\sort.exe input.txt > output.txt
Remove-Item Env:NEWOS_PROFILE
.\build\profile-windows\normal\profiler.exe --thread-summary tests/tmp/sort.nprof
```

For function names, export symbols from the unstripped normal PE using
`llvm-nm -n build/profile-windows/normal/sort.exe | Set-Content -Encoding ascii sort.nm`
in PowerShell, then pass `-m sort.nm`. The reader infers the Windows image relocation from matching
function addresses. Profiling uses buffered Win32 I/O and the performance
counter; it has no C runtime dependency. Instrumentation and shared trace
buffer locking distort short-run timing, so measure worker-count speedup with
an ordinary unprofiled executable separately. A trace capped by
`NEWOS_PROFILE_MAX_EVENTS` may end with open frames.

`LINKER_REPORTS=1` asks the Linux newlinker path to write maps under
`build/freestanding-linux-x86_64/.maps/`. Those maps are the preferred symbol
source for compact Linux freestanding binaries built with the project linker.

For compact macOS project-linked Mach-O binaries, also ask the linker for maps
so addresses can be named after ASLR slides the executable at run time:

```
mkdir -p build/profile-maps
make freestanding PROFILE=1 MACOS_NEWLINKER_MAP_DIR=build/profile-maps
NEWOS_PROFILE=zip.nprof build/newlinker-macos-aarch64/zip out.zip input.txt
build/newlinker-macos-aarch64/profiler -m build/profile-maps/zip.map zip.nprof
```

When `PROFILE=1` is enabled, the build adds
`-finstrument-functions -fno-omit-frame-pointer -fno-inline` and links the small
platform hook implementation. The runtime is inactive unless `NEWOS_PROFILE`
names an output file. Set `NEWOS_PROFILE=0`, `off`, `false`, or `no` to force
profiling off for a profiled binary.

Runtime hooks emit trace lines in this format:

```
enter TIME_NS ADDRESS
exit  TIME_NS ADDRESS
enter TIME_NS THREAD_ID ADDRESS
exit  TIME_NS THREAD_ID ADDRESS
```

Aliases `e`/`x` and `+`/`-` are also accepted. `TIME_NS` is a monotonic timestamp
in nanoseconds. `THREAD_ID`, when present, is an unsigned numeric thread id.
`ADDRESS` may be decimal, hexadecimal with `0x`, or a full-width hex address
such as those emitted by `nm`. The two-field event form remains accepted for old
single-thread traces and is treated as thread 0.

The bundled Linux, macOS/aarch64, and native Windows runtimes write the
thread-id form. They also understand these environment variables:

- `NEWOS_PROFILE=PATH` - write a trace to PATH. Values `0`, `off`, `false`, and
  `no` disable tracing even for a profiled binary.
- `NEWOS_PROFILE_MAX_EVENTS=N` - stop writing after N instrumentation events.
  This is useful for very hot tools where a complete trace would be huge.
- `NEWOS_PROFILE_SKIP_EVENTS=N` - skip the first N events before writing. Use
  this to move a bounded trace window past startup or archive setup.
- `NEWOS_PROFILE_WORKER_ONLY=1` - record only non-initial thread events. This is
  useful when profiling `RtTaskPool` worker phases without spending the trace
  budget on main-thread setup.

## OPTIONS

- `-m SYMBOLS`, `--symbols SYMBOLS`, `--map SYMBOLS` - read address-to-function
  names. Accepted symbol formats are:

  ```
  0x401000 function_name
  0000000000401000 T function_name
  symbol 0x0000000100001000 64 __TEXT,__text _function_name path.o
  0x0000000000401000 96 .text.function_name path.o why=live
  ```

  The third form is the Mach-O project linker map format. The fourth form is
  the Linux newlinker live-section map format generated by `LINKER_REPORTS=1`.
  When trace addresses are ASLR-slid relative to a newlinker map, `profiler`
  infers the slide from matching function addresses and applies it
  automatically.

- `-n COUNT`, `--limit COUNT` - print only the top COUNT functions. The default
  is 30. Use 0 to print all functions.
- `--sort self` - sort by self time. This is the default.
- `--sort total` - sort by inclusive time.
- `--sort calls` - sort by call count.
- `--sort addr` - sort by function address.
- `--min-self-ms N` - hide functions whose self time is below N milliseconds.
- `--min-total-ms N` - hide functions whose inclusive time is below N
  milliseconds.
- `--max-events N` - stop reading after N trace events. The stderr diagnostics
  report `trace_limited_at=N` when this limit is reached.
- `--thread-summary`, `--threads` - write per-thread event counts, root time,
  maximum stack depth, open frames, and unmatched exits to standard error.
- `--write-call-graph-profile FILE` - write stable symbol-based weights for
  `linker --call-graph-profile FILE`. Node records use inclusive nanoseconds;
  edge records use observed caller-to-callee call counts. Unsymbolized
  addresses are omitted, so use a linker map from the exact instrumented
  binary.
- `--csv` - write machine-readable CSV with nanosecond values.
- `--help-instrumentation` - print the expected GCC/Clang instrumentation flags
  and trace format.
- `-h`, `--help` - show usage.

## OUTPUT

Text output uses tab-separated columns:

```
rank    calls   self_ms total_ms max_ms self% total% avg_self_ms avg_total_ms address function
1       42      12.300  30.100   2.400  40.86 100.00 0.292       0.716        0x401000 parse
```

Definitions:

- `calls` - number of function-entry events.
- `self_ms` - time spent in the function body, excluding child calls.
- `total_ms` - inclusive time from function entry to matching exit.
- `max_ms` - largest inclusive duration observed for one call.
- `self%` and `total%` - percentages relative to the largest inclusive function
  total in the trace, normally `main` for a complete single-threaded trace.
- `avg_self_ms` and `avg_total_ms` - per-call averages.

Diagnostics about event counts, function counts, thread counts, malformed lines,
unmatched exits, stack overflows, open frames, hidden rows, and trace limits are
written to standard error. Open frames are expected when a trace is intentionally
bounded through `NEWOS_PROFILE_MAX_EVENTS` or `--max-events` and the limit cuts
through live stacks; unmatched exits usually mean records were lost or mixed
without thread ids.

With `--thread-summary`, standard error includes:

```text
profiler: thread id events root_ms max_depth open_frames unmatched_exits
profiler: thread 12345 31082 420.123 18 4 0
```

## EXAMPLES

Create a tiny trace by hand:

```
cat > trace.nprof <<'EOF'
enter 0 0x1000
enter 10 0x2000
exit 30 0x2000
exit 50 0x1000
EOF

cat > symbols.txt <<'EOF'
0x1000 main
0x2000 parse
EOF

profiler -m symbols.txt trace.nprof
profiler --sort total -n 10 -m symbols.txt trace.nprof
profiler --csv -m symbols.txt trace.nprof
profiler -m symbols.txt --write-call-graph-profile trace.cgprofile trace.nprof
```

The generated profile is line-oriented and independent of final addresses:

```text
# newos call graph profile v1
node 50 main
node 20 parse
edge 1 main parse
```

Apply it to a normal optimized link with:

```sh
linker --call-graph-profile trace.cgprofile --call-graph-order -o app @objects.rsp
```

For first-use locality rather than cumulative time, export the mapped functions
in order of first entry in the trace. This order is independent of the report
sort and row limit. Use `--max-events` to restrict it to a startup window.
An order with no mapped functions is an error.

```sh
profiler -m app.map --write-startup-order app.order app.nprof
linker --symbol-ordering-file app.order --call-graph-order -o app @objects.rsp
```

Threaded trace lines can be mixed safely when they include thread ids:

```text
enter 0 101 0x1000
enter 5 202 0x2000
exit  20 202 0x2000
exit  30 101 0x1000
```

With GNU `nm` output:

```
nm -n ./program > program.syms
profiler -m program.syms program.nprof
```

Newlinker freestanding binaries are intentionally compact and normally do not
carry a final symbol table, so `nm` may not be able to name their addresses. On
Linux x86-64, prefer `LINKER_REPORTS=1` and pass
`build/freestanding-linux-x86_64/.maps/TOOL.map` to `profiler -m`. On macOS
project-linked builds, prefer `MACOS_NEWLINKER_MAP_DIR=DIR` and pass the
matching `DIR/TOOL.map` file to `profiler -m`.

## CURRENT CAPABILITIES

- parses line-oriented GCC/Clang instrumentation traces
- reconstructs nested calls with a fixed-size stack per traced thread
- computes self time, total time, maximum inclusive call time, call count, and
  averages
- resolves exact or nearest-lower function addresses through simple symbol files
  or `nm -n` output; non-function `nm` symbols are ignored
- writes text or CSV reports
- writes stable weighted node/edge profiles for linker-guided function layout
- includes buffered Linux and macOS/aarch64 trace runtimes for `PROFILE=1`
  builds; the macOS runtime uses the arm64 virtual counter for timestamps so the
  instrumentation hot path does not issue timing syscalls
- supports bounded trace generation and bounded trace reading for very large
  profiles
- can summarize per-thread event counts and stack health

## LIMITATIONS

- this is an instrumentation trace reporter, not a sampling profiler
- `PROFILE=1` currently targets GCC/Clang based Linux and macOS/aarch64
  project-linked builds; `ncc` is not yet a suitable C compiler for this
  workflow
- the runtime writes buffered text traces; this is much cheaper than flushing
  every event, but still high overhead compared with no profiling
- timings are best used comparatively inside one run, not as exact wall-clock
  runtime measurements
- traces without thread ids are treated as one thread; interleaved multi-thread
  traces need the newer four-field trace format for reliable attribution
- instrumentation changes behavior because every instrumented function call runs
  enter/exit hooks; very small or hot functions can be distorted
- profiling builds use `-fno-inline` by default so function-level costs stay
  visible; normal optimized/LTO builds may inline or remove functions that you
  expected to see
- PIE/ASLR can shift addresses. `profiler` can infer the slide for newlinker map
  files, but use symbols or maps from the exact profiled binary when comparing
  raw addresses
- compact newlinker outputs usually do not include enough symbol information for
  `nm`; address-only reports still work, and linker maps are the preferred
  symbol source
- recursive functions are supported through stack nesting, but address-only
  symbolization cannot distinguish inlined call sites
- capped traces can end with open frames because the limit may cut through live
  stacks; use `--thread-summary` to distinguish expected truncation from
  unmatched exits
- async signal profiling, statistical sampling, call graph arc percentages in
  the human-readable report, and DWARF source-line attribution are outside the
  initial scope

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

time, top, ps, linker, readelf, objdump
