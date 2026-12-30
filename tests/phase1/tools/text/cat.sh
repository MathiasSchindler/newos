#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir cat)

note "phase1 text: cat"

printf 'alpha\n' > "$WORK_DIR/left.txt"
printf 'beta\ngamma\n' > "$WORK_DIR/right.txt"

printf 'alpha\nbeta\ngamma\n' > "$WORK_DIR/raw.expected"
"${TEST_BIN_DIR}/cat" "$WORK_DIR/left.txt" "$WORK_DIR/right.txt" > "$WORK_DIR/raw.out"
assert_files_equal "$WORK_DIR/raw.expected" "$WORK_DIR/raw.out" "cat raw path did not concatenate files"
"${TEST_BIN_DIR}/cat" -u "$WORK_DIR/left.txt" "$WORK_DIR/right.txt" > "$WORK_DIR/raw_u.out"
assert_files_equal "$WORK_DIR/raw.expected" "$WORK_DIR/raw_u.out" "cat -u raw path did not concatenate files"
printf 'stdin-data\n' | "${TEST_BIN_DIR}/cat" - > "$WORK_DIR/stdin.out"
assert_file_contains "$WORK_DIR/stdin.out" '^stdin-data$' "cat raw path did not read stdin marker"

"${TEST_BIN_DIR}/cat" -n "$WORK_DIR/left.txt" "$WORK_DIR/right.txt" > "$WORK_DIR/out.txt"

assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*1[[:space:]]alpha$' "cat -n did not number the first line"
assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*2[[:space:]]beta$' "cat did not concatenate the second line correctly"
assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*3[[:space:]]gamma$' "cat did not continue numbering across files"

printf 'alpha\n\n\nbeta\n' > "$WORK_DIR/flags.txt"
"${TEST_BIN_DIR}/cat" -b "$WORK_DIR/flags.txt" > "$WORK_DIR/cat_b.out"
assert_file_contains "$WORK_DIR/cat_b.out" '^[[:space:]]*2[[:space:]]beta$' "cat -b did not skip blank lines when numbering"
"${TEST_BIN_DIR}/cat" -s "$WORK_DIR/flags.txt" > "$WORK_DIR/cat_s.out"
printf 'alpha\n\nbeta\n' > "$WORK_DIR/cat_s.expected"
assert_files_equal "$WORK_DIR/cat_s.expected" "$WORK_DIR/cat_s.out" "cat -s did not squeeze repeated blank lines"
printf 'A\tB\001\n' > "$WORK_DIR/cat_visible.txt"
"${TEST_BIN_DIR}/cat" -A "$WORK_DIR/cat_visible.txt" > "$WORK_DIR/cat_visible.out"
assert_file_contains "$WORK_DIR/cat_visible.out" '^A\^IB\^A\$$' "cat -A did not render control characters visibly"

printf '%016384d' 0 > "$WORK_DIR/first"
printf '\t\200\377\n\n\nlast' > "$WORK_DIR/second"
printf '     1\t%016384d^IM-^@M-^?$\n$\n     2\tlast' 0 > "$WORK_DIR/combined.expected"
"$TEST_BIN_DIR/cat" -bsA "$WORK_DIR/first" "$WORK_DIR/second" > "$WORK_DIR/combined"
assert_files_equal "$WORK_DIR/combined.expected" "$WORK_DIR/combined" "cat lost numbering or control bytes across buffers and files"
if "$TEST_BIN_DIR/cat" -n "$WORK_DIR/left.txt" < "$WORK_DIR/left.txt" 1<&0 2>/dev/null; then
    fail "cat ignored final buffered output failure"
fi

ODD_FILE="$WORK_DIR/odd name [v1] !.txt"
printf 'odd-data\n' > "$ODD_FILE"
"${TEST_BIN_DIR}/cat" "$ODD_FILE" > "$WORK_DIR/odd.out"
assert_file_contains "$WORK_DIR/odd.out" '^odd-data$' "cat did not read a safely quoted odd filename"
