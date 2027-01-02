#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

phase1_compiler_setup frontend

if [ "$RUN_TARGET" = linux-x86_64 ]; then
    (ulimit -s 256; exec "$TEST_BIN_DIR/ncc" --version) > "$WORK_DIR/version"
    assert_file_contains "$WORK_DIR/version" '^ncc stage0$' "version should not reserve the compiler workspace"
    (ulimit -s 256; exec "$TEST_BIN_DIR/ncc" --help) > "$WORK_DIR/help" 2>&1
    assert_file_contains "$WORK_DIR/help" '^Usage: ncc ' "help should not reserve the compiler workspace"
fi

cat > "$WORK_DIR/sample.c" <<'EOF'
int main(void) {
    /* block comment coverage */
    // stage0 token coverage
    return 42;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-tokens "$WORK_DIR/sample.c" > "$WORK_DIR/tokens.out"
assert_file_contains "$WORK_DIR/tokens.out" 'keyword int' "compiler token stream missing int keyword"
assert_file_contains "$WORK_DIR/tokens.out" 'identifier main' "compiler token stream missing main identifier"
assert_file_contains "$WORK_DIR/tokens.out" 'number 42' "compiler token stream missing numeric literal"
assert_file_contains "$WORK_DIR/tokens.out" 'punct {' "compiler token stream missing punctuation"
assert_file_contains "$WORK_DIR/tokens.out" 'eof <eof>' "compiler token stream missing eof marker"

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --target macos-aarch64 --dump-tokens "$WORK_DIR/sample.c" > /dev/null
"${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/sample.c" > "$WORK_DIR/ast.out"
assert_file_contains "$WORK_DIR/ast.out" '^function main$' "compiler AST output missing main function"
"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/sample.c" > "$WORK_DIR/ir.out"
assert_file_contains "$WORK_DIR/ir.out" '^func main' "compiler IR output missing function header"
assert_file_contains "$WORK_DIR/ir.out" '^ret 42$' "compiler IR output missing return instruction"

(
    ncc_dir=$(CDPATH= cd -- "$TEST_BIN_DIR" && pwd)
    cd "$WORK_DIR"
    ncc="$ncc_dir/ncc"
    "$ncc" --dump-tokens < sample.c > stdin.tokens
    "$ncc" --dump-ast - < sample.c > stdin.ast
    "$ncc" --dump-ir -o - < sample.c > stdin.ir
    assert_files_equal tokens.out stdin.tokens "stdin tokens differ from file input"
    assert_files_equal ast.out stdin.ast "stdin AST differs from file input"
    assert_files_equal ir.out stdin.ir "stdin IR differs from file input"
    "$ncc" -fsyntax-only < sample.c > syntax.stdout
    [ ! -s syntax.stdout ] || fail "syntax check wrote to stdout"
    printf '#define VALUE 42\n' > stream.h
    printf '#include "stream.h"\nint answer = VALUE + EXTRA;\n' |
        "$ncc" -E -DEXTRA=1 > stdin.i
    assert_file_contains stdin.i 'int answer = 42 + 1;' "stdin lost current directory or preprocessor options"

    "$ncc" -S sample.c
    cat sample.c | "$ncc" > default.s
    assert_files_equal sample.s default.s "piped source should default to assembly"
    cp sample.c forced.s
    for target in macos-aarch64 linux-aarch64 linux-x86_64; do
        "$ncc" --target "$target" -S sample.c -o expected.s
        "$ncc" --target "$target" -x c -S -o - - < sample.c > stdin.s
        assert_files_equal expected.s stdin.s "explicit stdin assembly differs on $target"
        "$ncc" --strict-integrated --target "$target" -c sample.c
        "$ncc" --strict-integrated --target "$target" -x c -c forced.s -o - > forced.o
        assert_files_equal sample.o forced.o "-x c did not override the assembly suffix on $target"
        "$ncc" --strict-integrated --target "$target" -c --toolchain-report < sample.c > stdin.o 2> report
        assert_files_equal sample.o stdin.o "binary stdout differs on $target"
        assert_file_contains report 'external_assemblies=0 external_links=0' "missing stderr toolchain report"
        "$ncc" --strict-integrated --target "$target" -c - -o piped.o < sample.c > empty
        [ ! -s empty ] || fail "named object output leaked to stdout"
        assert_files_equal sample.o piped.o "named object from stdin differs on $target"
    done
    [ ! -e ./- ] && [ ! -e ./-.s ] && [ ! -e ./-.o ] && [ ! -e a.out ] || fail "stream modes created stray files"
    if printf 'int bad(void){return missing;}\n' | "$ncc" -c > invalid.stdout 2> invalid.stderr; then
        fail "invalid C on stdin was accepted"
    fi
    [ ! -s invalid.stdout ] && [ -s invalid.stderr ] || fail "stdin diagnostics contaminated object output"
    if "$ncc" -S - - < sample.c > empty 2> duplicate.err; then
        fail "stdin was accepted twice"
    fi
    if "$ncc" -x unknown - < sample.c > empty 2> language.err; then
        fail "unsupported stdin language was accepted"
    fi
    if printf '%s\n' '- result.o' | "$ncc" --compile-manifest - 2> conflict.err; then
        fail "manifest and source shared stdin"
    fi
)

cat > "$WORK_DIR/constant_fold.c" <<'EOF'
int main(void) {
    return (6 * 7) - (2 + 1);
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/constant_fold.c" > "$WORK_DIR/constant_fold_ir.out"
assert_file_contains "$WORK_DIR/constant_fold_ir.out" '^ret 39$' "compiler IR optimizer did not fold a pure integer expression"

cat > "$WORK_DIR/diagnostic.c" <<'EOF'
static int add(int x) { return x+1; }
int local(void) { int n=3; return n+4; }
int main(int argc, char **argv) { return add(argc); }
EOF
"$TEST_BIN_DIR/ncc" --dump-ir "$WORK_DIR/diagnostic.c" > "$WORK_DIR/default.ir"
"$TEST_BIN_DIR/ncc" --dump-ir -fno-inline "$WORK_DIR/diagnostic.c" > "$WORK_DIR/noinline.ir"
"$TEST_BIN_DIR/ncc" --dump-ir -fno-constant-propagation "$WORK_DIR/diagnostic.c" > "$WORK_DIR/noprop.ir"
assert_file_contains "$WORK_DIR/default.ir" '^ret .*argc.*+.*1' "default inlining did not run"
assert_file_contains "$WORK_DIR/default.ir" '^ret 7$' "default propagation did not run"
assert_file_contains "$WORK_DIR/noinline.ir" '^ret add(argc)$' "diagnostic flag did not disable inlining"
assert_file_contains "$WORK_DIR/noinline.ir" '^ret 7$' "disabling inlining also disabled propagation"
assert_file_contains "$WORK_DIR/noprop.ir" '^ret n.*+.*4$' "diagnostic flag did not disable propagation"
assert_file_contains "$WORK_DIR/noprop.ir" '^ret .*argc.*+.*1' "disabling propagation also disabled inlining"

cat > "$WORK_DIR/inline_budget.c" <<'EOF'
static unsigned mix(unsigned x) { return (x*65539U+3U) ^ (x*131071U+5U); }
unsigned repeated(unsigned a, unsigned b) { return mix(a)+mix(b)+mix(a)+mix(b); }
unsigned folded(void) { return mix(0U); }
EOF
"$TEST_BIN_DIR/ncc" --dump-ir "$WORK_DIR/inline_budget.c" > "$WORK_DIR/inline_budget.ir"
assert_file_contains "$WORK_DIR/inline_budget.ir" '^ret .*mix(a).*mix(b)' "inliner duplicated a costly repeated helper"
assert_file_contains "$WORK_DIR/inline_budget.ir" '^ret 6U$' "size budget blocked a constant call fold"

cat > "$WORK_DIR/typed_inline.c" <<'EOF'
static unsigned int mix(unsigned int a, unsigned int b) { return a * 3U + b; }
int main(void) {
    unsigned int seed = mix(4294967295U,5U);
    { seed <<= 3; }
    return seed;
}
EOF
"$TEST_BIN_DIR/ncc" --dump-ir "$WORK_DIR/typed_inline.c" > "$WORK_DIR/typed_inline.ir"
assert_file_contains "$WORK_DIR/typed_inline.ir" '^ret 16U$' "typed call folding or scope propagation lost unsigned wrap"
if grep -Eq 'store seed|decl local obj unsigned int seed|^func mix ' "$WORK_DIR/typed_inline.ir"; then
    fail "compiler retained a dead store, propagated local or fully inlined static helper"
fi

cat > "$WORK_DIR/constant_branch.c" <<'EOF'
int main(void) {
    if (1 < 2) {
        return 7;
    }
    return 9;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/constant_branch.c" > "$WORK_DIR/constant_branch_ir.out"
if grep -q '^brfalse ' "$WORK_DIR/constant_branch_ir.out"; then
    fail "compiler IR optimizer did not simplify a constant branch"
fi
if grep -q '^ret 9$' "$WORK_DIR/constant_branch_ir.out"; then
    fail "compiler IR optimizer did not prune unreachable IR after a constant branch"
fi

cat > "$WORK_DIR/identity_fold.c" <<'EOF'
int main(int argc, char **argv) {
    (void)argv;
    return ((argc + 0) ^ 0);
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/identity_fold.c" > "$WORK_DIR/identity_fold_ir.out"
assert_file_contains "$WORK_DIR/identity_fold_ir.out" '^ret argc$' "compiler IR optimizer did not simplify neutral arithmetic identities"

cat > "$WORK_DIR/identity_chain_fold.c" <<'EOF'
int main(int argc, char **argv) {
    int value = argc;
    (void)argv;
    value = ((value + 0) * 1) - 0;
    return value ^ 0;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/identity_chain_fold.c" > "$WORK_DIR/identity_chain_fold_ir.out"
assert_file_contains "$WORK_DIR/identity_chain_fold_ir.out" '^store value <- argc$' "compiler IR optimizer did not propagate a tracked local through chained neutral identities"
assert_file_contains "$WORK_DIR/identity_chain_fold_ir.out" '^ret value$' "compiler IR optimizer did not simplify a chained neutral return expression"
if grep -q '\+ 0\|\* 1\|- 0\|\^ 0' "$WORK_DIR/identity_chain_fold_ir.out"; then
    fail "compiler IR optimizer left neutral arithmetic operators in chained expressions"
fi

cat > "$WORK_DIR/side_effect_identity.c" <<'EOF'
static int bump(int *slot) {
    *slot += 1;
    return *slot;
}

int main(void) {
    int value = 2;
    return bump(&value) + 0;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/side_effect_identity.c" > "$WORK_DIR/side_effect_identity_ir.out"
assert_file_contains "$WORK_DIR/side_effect_identity_ir.out" '^ret bump(&value)$' "compiler IR optimizer dropped a side-effecting call while folding a neutral arithmetic identity"


cat > "$WORK_DIR/logical_short_circuit_fold.c" <<'EOF'
static int bump(int *slot) {
    *slot += 1;
    return *slot;
}

int main(void) {
    int value = 4;
    return (0 && bump(&value)) || (1 || bump(&value));
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/logical_short_circuit_fold.c" > "$WORK_DIR/logical_short_circuit_fold_ir.out"
assert_file_contains "$WORK_DIR/logical_short_circuit_fold_ir.out" '^ret 1$' "compiler IR optimizer did not fold constant short-circuit logical expressions"
if grep -q 'bump(&value)' "$WORK_DIR/logical_short_circuit_fold_ir.out"; then
    fail "compiler IR optimizer kept unreachable short-circuit calls"
fi

cat > "$WORK_DIR/typedef_struct_local.c" <<'EOF'
typedef struct {
    unsigned char bytes[128];
} State;

int main(void) {
    State state;
    state.bytes[0] = 'x';
    return state.bytes[0] == 'x' ? 0 : 1;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/typedef_struct_local.c" > "$WORK_DIR/typedef_struct_local_ir.out"
assert_file_contains "$WORK_DIR/typedef_struct_local_ir.out" '^decl local obj struct:State state$' "compiler lost a typedef-backed struct local and lowered it as a plain scalar"

cat > "$WORK_DIR/local.h" <<'EOF'
#ifndef LOCAL_H
#define LOCAL_H
#define FEATURE_VALUE 7
#endif
EOF

cat > "$WORK_DIR/preprocess.c" <<'EOF'
#include "local.h"
#define ALIAS_ZERO ZERO_VALUE
#define ZERO_VALUE 0U
#define ALIAS_ONE ONE_VALUE
#define ONE_VALUE 1
#if defined(__APPLE__)
int platform_value = 1;
#else
int platform_value = 0;
#endif
#if defined(ALIAS_ZERO) && ALIAS_ZERO == 0U && (ALIAS_ONE != 0 || defined(MISSING_VALUE))
int expression_value = 3;
#else
int expression_value = 4;
#endif
int main(void) { return FEATURE_VALUE; }
EOF

"${TEST_BIN_DIR}/ncc" --preprocess --target macos-aarch64 "$WORK_DIR/preprocess.c" > "$WORK_DIR/preprocess.out"
assert_file_contains "$WORK_DIR/preprocess.out" 'int platform_value = 1;' "preprocessor did not keep the macOS branch"
assert_file_contains "$WORK_DIR/preprocess.out" 'int expression_value = 3;' "preprocessor did not evaluate macro aliases and logical operators"
assert_file_contains "$WORK_DIR/preprocess.out" 'return 7;' "preprocessor did not expand an object-like macro"
if grep -q 'platform_value = 0' "$WORK_DIR/preprocess.out"; then
    fail "preprocessor kept an inactive conditional branch"
fi

mkdir -p "$WORK_DIR/includes" "$WORK_DIR/first" "$WORK_DIR/second"
cat > "$WORK_DIR/includes/reuse.h" <<'EOF'
#ifndef REUSE_H
#define REUSE_H
int selected(void) { return fallback; }
#if MODE == 1
#define RESULT(x) ((x) + 1)
#else
#define RESULT(x) ((x) + 2)
#endif
#endif
EOF
printf '#define MODE 1\nint fallback = 11;\n' > "$WORK_DIR/first/config.h"
printf '#define MODE 2\n#define fallback 23\n' > "$WORK_DIR/second/config.h"
printf 'typedef volatile int Item;\nint adjust(int);\n' >> "$WORK_DIR/first/config.h"
printf 'typedef unsigned long Item;\nlong adjust(long);\n' >> "$WORK_DIR/second/config.h"
for unit in first second; do
    cat > "$WORK_DIR/$unit/unit.c" <<'EOF'
#include "config.h"
#include <reuse.h>
#include <reuse.h>
int value(void) { return RESULT(MODE); }
int width(Item n) { (void)n; return sizeof(Item); }
EOF
done
(
    ncc_dir=$(CDPATH= cd -- "$TEST_BIN_DIR" && pwd)
    cd "$WORK_DIR"
    printf '%s\n' 'first/unit.c first.o' 'second/unit.c second.o' > reuse.lst
    "$ncc_dir/ncc" --target macos-aarch64 -I includes --compile-manifest reuse.lst
    "$ncc_dir/ncc" --target macos-aarch64 -I includes -c second/unit.c -o fresh.o
    assert_files_equal second.o fresh.o "shared header reused a previous unit's macros, include path or guard"
    printf 'first/unit.c\tfirst.s\r\n# comment\n\nsecond/unit.c second.s' |
        "$ncc_dir/ncc" --target macos-aarch64 -I includes -S --compile-manifest -
    for unit in first second; do
        "$ncc_dir/ncc" --target macos-aarch64 -I includes -S "$unit/unit.c" -o fresh.s
        assert_files_equal "$unit.s" fresh.s "stale state in streamed assembly manifest"
    done
    printf 'first/unit.c\nsecond/unit.c\n' |
        "$ncc_dir/ncc" -I includes -fsyntax-only --compile-manifest - > syntax.out
    [ ! -s syntax.out ] && [ ! -e unit.o ] || fail "syntax manifest produced output"
    printf 'int bad(void) { return undeclared; }\n' > invalid.c
    if printf 'first/unit.c\ninvalid.c\n' |
        "$ncc_dir/ncc" -I includes -fsyntax-only --compile-manifest - 2> invalid.err; then
        fail "syntax manifest ignored an invalid later unit"
    fi
    assert_file_contains invalid.err 'invalid.c' "syntax manifest did not identify the failing unit"
    if printf 'first/unit.c ok.o\nsecond/unit.c\nfirst/unit.c late.o\n' |
        "$ncc_dir/ncc" -I includes --compile-manifest - 2> malformed.err; then
        fail "object manifest accepted a missing output"
    fi
    [ -s ok.o ] && [ ! -e late.o ] || fail "object manifest did not stop at the first bad record"
    assert_file_contains malformed.err 'invalid compile manifest' "missing manifest diagnostic"
)

cat > "$WORK_DIR/redefine.c" <<'EOF'
#include "local.h"
#define FEATURE_VALUE(x) \
    [x]
FEATURE_VALUE(9) "FEATURE_VALUE" /* FEATURE_VALUE */ FEATURE_VALUE
#include "local.h"
FEATURE_VALUE(8)
#undef LOCAL_H
#include "local.h"
FEATURE_VALUE
EOF
"$TEST_BIN_DIR/ncc" -E "$WORK_DIR/redefine.c" > "$WORK_DIR/redefine.out"
printf '\n\n\n\n\n[9] "FEATURE_VALUE"    FEATURE_VALUE\n\n\n\n\n[8]\n\n\n\n\n\n7\n' > "$WORK_DIR/redefine.expected"
assert_files_equal "$WORK_DIR/redefine.out" "$WORK_DIR/redefine.expected" "macro redefinition, guard reset or exact output changed"

mkdir -p "$WORK_DIR/include-chain"
i=0
while [ "$i" -lt 12 ]; do
    next=$((i + 1))
    printf '#include "chain%d.h"\n' "$next" > "$WORK_DIR/include-chain/chain$i.h"
    i=$next
done
printf 'int include_chain_value = 12;\n' > "$WORK_DIR/include-chain/chain12.h"
cat > "$WORK_DIR/include_chain.c" <<'EOF'
#include "include-chain/chain0.h"
int main(void) { return include_chain_value; }
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-tokens "$WORK_DIR/include_chain.c" > "$WORK_DIR/include_chain_tokens.out"
assert_file_contains "$WORK_DIR/include_chain_tokens.out" 'identifier include_chain_value' "preprocessor should handle nested includes without exhausting the stack"

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$ROOT_DIR/src/tools/printf.c" > "$WORK_DIR/repo_ast.out"
repo_ast=$(tr -d '\r' < "$WORK_DIR/repo_ast.out")
case "$repo_ast" in
    *"function parse_integer_value"* ) ;;
    * ) fail "compiler parser did not accept repo source or missed function summary" ;;
esac

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$ROOT_DIR/src/tools/env.c" > "$WORK_DIR/repo_env_ast.out"
assert_file_contains "$WORK_DIR/repo_env_ast.out" '^function main$' "compiler parser did not accept env.c cleanly"
assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$ROOT_DIR/src/tools/sh.c" > "$WORK_DIR/repo_sh_ast.out"
assert_file_contains "$WORK_DIR/repo_sh_ast.out" '^function sh_run_list$' "compiler parser did not accept sh.c cleanly"

cat > "$WORK_DIR/extern_redecl.c" <<'EOF'
extern int shared_value;
int shared_value;

int main(void) {
    extern int shared_value;
    return shared_value;
}
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/extern_redecl.c" > "$WORK_DIR/extern_redecl.out"
assert_file_contains "$WORK_DIR/extern_redecl.out" '^function main$' "compiler rejected a compatible extern redeclaration"

cat > "$WORK_DIR/gnu_attribute.c" <<'EOF'
static __attribute__((no_stack_protector))
int guarded_read(unsigned long *slot) {
    *slot = 7;
    return 0;
}

__attribute__((noreturn, no_stack_protector))
void stop_now(void) {
    for (;;) {
    }
}

int main(void) {
    unsigned long value = 0;
    return guarded_read(&value) == 0 && value == 7 ? 0 : 1;
}
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/gnu_attribute.c" > "$WORK_DIR/gnu_attribute.out"
assert_file_contains "$WORK_DIR/gnu_attribute.out" '^function guarded_read$' "compiler rejected GNU attributes before a function declarator"
assert_file_contains "$WORK_DIR/gnu_attribute.out" '^function stop_now$' "compiler rejected GNU attributes before declaration specifiers"

cat > "$WORK_DIR/gnu_asm.c" <<'EOF'
int main(void) {
    register long x0 __asm__("x0") = 0;
    __asm__ volatile("" : "+r"(x0) : : "memory");
    return (int)x0;
}
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/gnu_asm.c" > "$WORK_DIR/gnu_asm.out"
assert_file_contains "$WORK_DIR/gnu_asm.out" '^function main$' "compiler rejected GNU asm labels or asm statements"

cat > "$WORK_DIR/for_scope.c" <<'EOF'
int main(void) {
    for (int i = 0; i < 2; i += 1) {
    }
    for (int i = 0; i < 2; i += 1) {
    }
    return 0;
}
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/for_scope.c" > "$WORK_DIR/for_scope.out"
assert_file_contains "$WORK_DIR/for_scope.out" '^function main$' "compiler did not keep for-loop declarations scoped to the loop"

cat > "$WORK_DIR/empty_external_declaration.c" <<'EOF'
;
int first(void) { return 0; }
;
int main(void) { return first(); }
;
EOF

assert_command_succeeds "${TEST_BIN_DIR}/ncc" --target macos-aarch64 --dump-ast "$WORK_DIR/empty_external_declaration.c" > "$WORK_DIR/empty_external_declaration_macos.out"
assert_file_contains "$WORK_DIR/empty_external_declaration_macos.out" '^function main$' "compiler rejected empty external declarations for macOS target parsing"
assert_command_succeeds "${TEST_BIN_DIR}/ncc" --target linux-x86_64 --dump-ast "$WORK_DIR/empty_external_declaration.c" > "$WORK_DIR/empty_external_declaration_linux.out"
assert_file_contains "$WORK_DIR/empty_external_declaration_linux.out" '^function first$' "compiler rejected empty external declarations for Linux target parsing"

cat > "$WORK_DIR/array_param_decay.c" <<'EOF'
static int first_char(char *argv[]) {
    return argv[0][0];
}

int main(void) {
    char *argv[2];
    argv[0] = "ok";
    argv[1] = 0;
    return first_char(argv) == 'o' ? 0 : 1;
}
EOF

"${TEST_BIN_DIR}/ncc" --dump-ir "$WORK_DIR/array_param_decay.c" > "$WORK_DIR/array_param_decay_ir.out"
if ! grep -q '^decl param obj char\*\* argv$' "$WORK_DIR/array_param_decay_ir.out" &&
   ! grep -q '^decl param obj char\*\[\] argv$' "$WORK_DIR/array_param_decay_ir.out"; then
    fail "compiler did not preserve pointer-style array parameter lowering in IR"
fi

cat > "$WORK_DIR/invalid.c" <<'EOF'
int main(void) {
    if (1 {
        return 0;
    }
}
EOF

if "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/invalid.c" > "$WORK_DIR/invalid.out" 2>&1; then
    fail "compiler parser unexpectedly accepted invalid syntax"
fi
assert_file_contains "$WORK_DIR/invalid.out" 'expected punctuation' "compiler parser missing syntax error message"

cat > "$WORK_DIR/semantic_error.c" <<'EOF'
int main(void) {
    int count = 1;
    int count = 2;
    return missing_value + count;
}
EOF

if "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/semantic_error.c" > "$WORK_DIR/semantic_error.out" 2>&1; then
    fail "compiler semantic analysis unexpectedly accepted duplicate or undeclared symbols"
fi
assert_file_contains "$WORK_DIR/semantic_error.out" 'duplicate declaration in the same scope\|use of undeclared identifier' "compiler semantic analysis missing symbol-table diagnostic"

cat > "$WORK_DIR/array_overflow.c" <<'EOF'
int oversized[18446744073709551615ULL * 2ULL];
EOF

if "${TEST_BIN_DIR}/ncc" --dump-ast "$WORK_DIR/array_overflow.c" > "$WORK_DIR/array_overflow.out" 2>&1; then
    fail "compiler unexpectedly accepted an overflowing array bound"
fi
assert_file_contains "$WORK_DIR/array_overflow.out" 'array bound is too large\|array size exceeds compiler limits' "compiler did not report an overflowing array bound cleanly"

pointer_file="$WORK_DIR/pointer_depth_limit.c"
printf 'int ' > "$pointer_file"
i=0
while [ "$i" -lt 80 ]; do
    printf '*' >> "$pointer_file"
    i=$((i + 1))
done
printf 'value;\n' >> "$pointer_file"

if "${TEST_BIN_DIR}/ncc" --dump-ast "$pointer_file" > "$WORK_DIR/pointer_depth_limit.out" 2>&1; then
    fail "compiler unexpectedly accepted excessive pointer nesting"
fi
assert_file_contains "$WORK_DIR/pointer_depth_limit.out" 'pointer depth exceeds compiler limit' "compiler did not stop excessive pointer nesting"

deep_init_file="$WORK_DIR/deep_initializer.c"
printf 'int nested = ' > "$deep_init_file"
i=0
while [ "$i" -lt 140 ]; do
    printf '{' >> "$deep_init_file"
    i=$((i + 1))
done
printf '0' >> "$deep_init_file"
i=0
while [ "$i" -lt 140 ]; do
    printf '}' >> "$deep_init_file"
    i=$((i + 1))
done
printf ';\n' >> "$deep_init_file"

if "${TEST_BIN_DIR}/ncc" --dump-ast "$deep_init_file" > "$WORK_DIR/deep_initializer.out" 2>&1; then
    fail "compiler unexpectedly accepted excessively deep initializer nesting"
fi
assert_file_contains "$WORK_DIR/deep_initializer.out" 'initializer nesting too deep' "compiler did not stop excessively deep initializer nesting"
