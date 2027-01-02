# COMPILER

## NAME

compiler - the `ncc` compiler and its internal architecture

## DESCRIPTION

The compiler lives in `src/compiler` and is exposed through the `ncc` tool. It
is best thought of as a practical project compiler: strong enough to build and
debug the repository's C subset, but still narrower than a full system C
compiler.

## CURRENT CAPABILITIES

- preprocessing with `-E`, `-I`, and simple `-DNAME=VALUE` defines
- token, AST, and IR dumps for debugging (`--dump-tokens`, `--dump-ast`,
  `--dump-ir`)
- parsing and semantic analysis for the bulk of the repository sources, including
  empty external declarations at translation-unit scope
- assembly generation for `linux-x86_64`, `linux-aarch64`, and
  `macos-aarch64`
- object emission for Linux x86-64 and AArch64 ELF and macOS AArch64 Mach-O
- self-hosted rebuilds of all 214 current tools as static no-libc Linux/x86-64
  executables, including `ncc` itself, using the in-tree linker for final links
- x86-64 and AArch64 binary64 scalar arithmetic and calls, local aggregate member
  designators, and the `pause` inline assembly used by the task pool
- native macOS/AArch64 object and executable validation for focused compiler
  frontend and backend coverage

## SUCCESS CRITERIA

The compiler is doing the right job when it can:

1. compile the shared runtime and support code used across the repository
2. compile the userland tools under `src/tools/`
3. rebuild itself in staged form with steadily less outside toolchain help
4. stay understandable enough that contributors can still debug and extend it

## WORKFLOW

Compilation proceeds in these layers:

1. `source.c` — file loading and location tracking
2. `preprocessor.c` — macro expansion and conditional compilation
3. `lexer.c` — tokenization
4. `parser*.c` — AST construction
5. `semantic.c` — type checking and semantic validation
6. `ir.c` — lowering to the internal linear IR
7. `backend*.c` — target-specific code generation
8. `object_writer*.c` — instruction encoding, relocation and object serialization
9. `driver.c` — command-line handling and orchestration

The current optimization work should stay in the target-neutral layers when
possible. A small IR cleanup pass already folds pure integer expressions and
same-value integer comparisons, simplifies neutral arithmetic identities and
safe short-circuit logical expressions, folds some side-effect-free same-arm
conditional expressions, and prunes unreachable instructions after constant
control-flow before any backend-specific assembly is emitted. Backend code
generation also applies small target-specific instruction selections, such as
shift-based scaling for power-of-two pointer offsets.

There is one default optimization pipeline, including for `-O0`. Diagnostic
switches `-fno-inline` and `-fno-constant-propagation` apply both to individual
inputs and to the combined `-flto` pass. A syntax-only invocation skips it.
The integer folder models LP64 signed and unsigned arithmetic and declines
unsafe folds. Indirect writes invalidate local facts. The IR tracks
potentially volatile names conservatively, so a shadowed name or hash
collision may inhibit a rewrite without disabling unrelated optimizations.
Object layout uses eight-byte pointers on both architectures, independently
of the stack slots used for temporary values.

Switch dispatch retains the promoted selector in the result register and
compares it with constant cases without leaving a temporary on the stack.
Pointer updates use the indexed element stride. Unevaluated `sizeof` operands
use expression types rather than the width of the first token. The scalar
conversion path handles `_Bool` and integer/binary64 conversions, including
both signs of floating zero in truth tests.

`initg` records static storage initialization separately from executable
`store` instructions. This includes statics declared inside functions.
Designated elements are placed in storage order, with zero-filled gaps.
For symbolic addresses, ELF64 uses a RELA addend and Mach-O stores the
addend in the relocated data. Unsupported initializers are diagnosed during
data emission, which a syntax-only check does not run.

The frontend, inliner and LTO merger construct readable IR lines. After
inlining, the optimizer decodes instruction kinds, declaration widths,
typed literal values, operator precedence, matched delimiters and
function-scoped branch targets. Dropping an edge updates its target count.
The integer folder and backend share operand streams. Rewrites can still
produce text; changed instructions are decoded again before code generation.
Branch lowering and loop lookahead use bounded ranges of existing operands.
Integer facts survive lexical blocks when valid; declarations hide outer
facts, and control-flow joins and possible indirect writes invalidate them.
After propagation, the optimizer drops unread constant stores and their
automatic scalar declarations. The inliner indexes direct calls and
estimates duplication cost from call count, body operations, arguments
and literals. It credits removal of the original helper only when there
is no non-call use. Fully constant calls may still fold even when the
expansion budget rejects other calls. Address and callback references
keep internal functions live. Dead instructions are compacted once.

After compaction a lexical binding pass records uses, updates, address
escapes and last-use positions per declaration. The backend resolves call
references through a function index, including forward declarations, and
reserves aggregate result storage according to the referenced callees.
Indirect calls conservatively disqualify scalar leaf register allocation.

On AArch64 `backend_arm64_alloc.c` computes liveness to a fixed point over
the finalized IR's branches, fallthrough edges, switches and returns. Up to
64 eligible scalar declarations compete for registers, with extra weight
for loop uses. Each selected declaration has one register; others can share
it during gaps in its live range. Scalar leaves have seven caller-saved
slots. Other functions have ten callee-saved slots and three caller-saved
slots for values that do not span calls. Address-taken, shadowed and volatile
objects stay in memory. A volatile member does not disqualify an unrelated
local of the same name.

`backend_arm64.c` plans bounded integer expression trees before emitting
instructions, reusing scratch registers as subtrees finish. It can read
frame operands, fold scaled or constant offsets into loads and stores,
and issue independent reduction loads before their updates. Positive
32-bit constant divisors can use shifts, signed or unsigned reciprocal
multiplication, or a comparison for large unsigned word divisors. Signed
quotients truncate toward zero. Large non-power-of-two 64-bit remainders
retain hardware division when materializing a reciprocal and divisor would
be expensive. Products by powers of two and their immediate successors
can use shifts and shifted adds. Unsupported expressions, including
calls and side effects, retain the general lowering path.

Cached pointers can supply member and subscript addresses directly. Simple
cursor updates use scaled arithmetic or pre/post-indexed accesses with the
pointee's width and signedness. The emitter tracks register copies and
known signed and unsigned widths, skipping redundant extensions when only
the low word is needed. It can forward one exact-width nonvolatile frame
access, reuse identical side-effect-free indexed loads and omit dead simple
assignments. Potentially aliasing stores invalidate frame knowledge; calls
and control-flow boundaries discard local value facts.

Short counted loops can test at the backedge. Selected first-match scans
compare one or two unsigned bytes against full 16-byte groups within a
4 KiB subpage. The scalar test handles the first hit, page edges and tails.
Selected unit-stride loops use paired updating loads and stores for byte
and word transformations, comparisons, adjacent-word XOR sums and constant
remainders. Pure sums use four independent accumulators, a tree reduction
and a post-indexed scalar countdown that preserves the final index.
Widening reductions preserve 64-bit totals. Stores check the source/destination
distance before vector execution, and volatile operands are excluded.

The AArch64 target defines `__NCC_NEON__` for the project's
[integer intrinsic subset](../../src/arch/aarch64/ncc/arm_neon.h), not
the full Arm ACLE. It supports local byte and halfword vectors, interleaved
loads and stores, table lookups, masks, shifts, lane extraction and reductions
used by the memory, string, grep, wc, tr and Base64 modules. Fixed 128-bit
byte and halfword vector arguments share the AAPCS64 SIMD argument bank
with floating-point arguments. Results use `v0`. Stack-passed vector
parameters, tuple calls and a general vector ABI are outside this subset.
Narrowed masks use a 64-bit carrier. Small single-load wrappers and
zero-guarded trailing-zero reductions can inline; `-fno-inline` exercises
the actual calls. The string scanner uses a constrained volatile Q-load
assembly form, not general GNU assembly support. `-fno-vectorize` disables
automatic vectorization and the project feature macro, not explicit intrinsics.

The preprocessor rescans object-like aliases when they expand to a
function-like macro followed by arguments. `__has_builtin` reports the
available memory copy and fill builtins and, on AArch64, `__builtin_clz`,
`__builtin_ctzll` and `__builtin_bswap64`. The compiler does not need to
advertise a GCC or Clang version to use these paths.

AArch64 clears nonvolatile local aggregates with paired stores and copies
structures without introducing an external `memcpy` call. Large transfers
use a counted loop, with 64-byte NEON batches from 256 bytes onward and
exact-width tails. `-fno-vectorize` selects the scalar bulk loop instead.
Short, simple local integer arrays use packed stores. Longer literal and
integer initializers can copy a private constant template into independent
writable storage. Designators and expressions with side effects retain
their normal evaluation path.

The AArch64 emitter combines temporary stack transfers with pre/post-indexed
address updates and uses unscaled loads and stores for nearby frame slots.
The general expression evaluator holds pending scalar values and addresses
in `x5`-`x7`. Deeper nesting spills to aligned slots. Calls and exclusive
atomic updates save and restore live temporaries separately from ABI slots.
Constant subscripts can use direct byte offsets. The AArch64 target defines
`__NCC_UNALIGNED_WORD__` for the runtime's byte-aligned, aliasing scalar
word accesses. This does not advertise general NEON intrinsic support.
Constant materialization chooses a zero or inverted initial halfword and
patches only the remaining differing halfwords. When the frame consists of
callee saves alone, paired stores and loads also adjust the stack pointer.
Framed functions with multiple returns share their restore sequence.

`signature` records the fixed parameter classes for direct calls. AArch64
uses separate integer and binary64 register banks and packs overflow
arguments by declared width on Darwin or in eight-byte Linux slots.
The backend plans eligible fixed arguments before emitting them, reserving
each assigned register so later argument evaluation cannot overwrite it.
Single scalar arguments can use the result register directly. Calls requiring
stack arguments, indirect targets, aggregate results or unsupported argument
expressions retain the staged ABI path.
Supported flat integer structures of 4, 8, 12 or 16 bytes use general-purpose
registers when available. For larger indirect arguments, the caller supplies
a private copy. Indirect results use `x8`. This is not a complete
implementation of variadic or homogeneous aggregate ABIs. The x86-64
backend makes a private callee copy for its internal indirect convention.

Assembly and IR dumps use checked buffered output. For macOS AArch64 C
objects, the backend emits instruction words and typed relocation or branch
fixups without parsing assembly instructions. Labels and data directives
still use the line interface. Explicit assembly input retains its own reader.
Darwin objects preserve calls as relocations when subsections are enabled.
The project linker compacts live subsections and updates symbol values,
relocation offsets and the entry point before computing layout and rebases.
Paired page addends that address a merged global preserve the layout of
its data section without pinning unrelated functions. Safe code folding
compares direct-call-only functions after reachability analysis. Matching
relocations must name the same definitions, even when two different symbols
reside in one indivisible input section. Non-call uses preserve identity.
Compiler-owned `l_ncc_str` symbols delimit immutable bytes in `__TEXT,__const`;
pooling compares their entire contents, including embedded zeros. It does
not merge named C objects merely because they have the same initializer.
The ELF writer tracks named fragments of the text, data and BSS
buffers. Symbols and relocation offsets are relative to their fragment;
calls crossing section boundaries must remain relocatable. The encoders
accept the backend's instruction subset, not arbitrary `.s` input. The backend resets
counts and indexes per unit, borrows global initializers from the IR and
allocates literal bytes only for live strings.

The driver represents C from stdin as the input path `-`. The source
loader borrows descriptor 0 and does not cache it. A single stream defaults
to assembly on stdout unless a stage or a named output is requested. Links
with stdin bypass combined IR compilation so an LTO fallback never has
to read the stream twice. Normal linking may still use temporary objects.

Multi-input and manifest builds are sequential. The driver resets the
parser, symbol scopes, volatile facts and IR arena between units while
retaining allocated capacity. A bounded invocation-local cache holds raw
file bytes and lexical summaries for simple header lines. Macros, include
guards and conditional directives are evaluated separately in each unit.
Keep sources and headers unchanged throughout the invocation. Manifests
are read one record at a time; see [ncc](../1/ncc.md).

## SELF-HOSTING STAGES

The practical progression looks like this:

1. bootstrap with the host compiler
2. compile the project's own runtime and userland reliably
3. rebuild the static no-libc tool set with `ncc` and the in-tree linker in a
  separate self-host tree
4. remove the remaining bootstrap and external assembler dependencies

On macOS arm64, `make selfhost` requires byte identity of the second and
third compiler images and the objects compiled for them. The final compiler
builds the macOS tool list with `--strict-integrated`. `make test-selfhost`
also compares project-linked programs with the system C compiler. See
[build](build.md) for the native adapter objects provided by Clang.

On Linux x86-64, `make test-selfhost` rebuilds the complete canonical tool list, runs a
no-libc smoke suite, and runs the native compiler regression suite through the
resulting `ncc`. `make test-static-pie` also rebuilds the PIE tree with the
resulting compiler and linker and checks for byte identity. Neither removes the initial host-compiler bootstrap,
Bash orchestration, or the external assembler used for `.S` sources.

## CONTRIBUTOR NOTES

- Front-end language work usually belongs in the preprocessor, lexer, parser, or
  semantic stages.
- ABI, calling convention, or register issues usually belong in
  `backend*.c` or `object_writer.c`.
- When debugging compiler changes, prefer `-E`, `-S`, or the `--dump-*`
  switches before assuming a runtime or linker bug.

## LIMITATIONS

- `ncc` targets the project's C subset, not full ISO C11 compatibility
- floating-point support is a subset, not full ISO C floating-point semantics
- `linux-aarch64` supports direct `-c` output but not in-tree executable
  linking or per-function/per-data ELF sections
- Optimization, debug-info emission, and linker sophistication are still modest

## SEE ALSO

man, ncc, project-layout, build, runtime, math
