#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir seq_yes)

note "phase1 text: seq/yes"

"${TEST_BIN_DIR}/seq" 2 2 6 > "$WORK_DIR/seq.out"
printf '2\n4\n6\n' > "$WORK_DIR/seq.expected"
assert_files_equal "$WORK_DIR/seq.expected" "$WORK_DIR/seq.out" "seq did not generate the expected arithmetic progression"

# Explicit fixed formatting keeps the exact decimal path as the integer reference.
check_seq_integer() {
    "${TEST_BIN_DIR}/seq" -f '%.0f' "$@" > "$WORK_DIR/seq.expected"
    "${TEST_BIN_DIR}/seq" "$@" > "$WORK_DIR/seq.out"
    assert_files_equal "$WORK_DIR/seq.expected" "$WORK_DIR/seq.out" "seq differs from exact decimal output: $*"
}

check_seq_integer 5
check_seq_integer -s ',' 8 10001
check_seq_integer -s '::' 93 7 20100
check_seq_integer -s '' 0 9 1100
check_seq_integer 999999999999999998 1000000000000000001
check_seq_integer -s '::' 3 -2
check_seq_integer -s '' -3 2 3
check_seq_integer 3 1 -2
check_seq_integer 9223372036854775805 9223372036854775807
check_seq_integer -9223372036854775806 -1 -9223372036854775808
check_seq_integer 9223372036854775804 2 9223372036854775807
check_seq_integer -9223372036854775805 -2 -9223372036854775808
check_seq_integer -s ',' 9223372036854775807 -9223372036854775808 -9223372036854775808
check_seq_integer 18446744073709551614 18446744073709551616
check_seq_integer -s ':' -9223372036854775808 1 -9223372036854774808
check_seq_integer -s '::' -5000 3 12000

if "${TEST_BIN_DIR}/seq" 10000 < "$WORK_DIR/seq.expected" 1<&0 2> "$WORK_DIR/seq.err"; then
    fail "seq ignored an integer output flush failure"
fi
assert_file_contains "$WORK_DIR/seq.err" 'write error' "seq did not diagnose an integer output failure"

"${TEST_BIN_DIR}/seq" -w -s ':' -2 4 10 > "$WORK_DIR/seq.out"
assert_line_equals "$WORK_DIR/seq.out" '-2:02:06:10' "seq -w did not pad integers to equal width"

seq_decimal_out=$("${TEST_BIN_DIR}/seq" -w 0.5 0.25 1.0 | tr -d '\r')
printf '%s\n' "$seq_decimal_out" > "$WORK_DIR/seq_decimal.out"
cat > "$WORK_DIR/seq_decimal.expected" <<'EOF'
0.50
0.75
1.00
EOF
assert_files_equal "$WORK_DIR/seq_decimal.expected" "$WORK_DIR/seq_decimal.out" "seq decimal stepping or -w formatting failed"

seq_format_out=$("${TEST_BIN_DIR}/seq" -s ',' -f 'item%.1f' 1 0.5 2 | tr -d '\r\n')
assert_text_equals "$seq_format_out" 'item1.0,item1.5,item2.0' "seq -f or separator handling failed"

seq_scientific_out=$("${TEST_BIN_DIR}/seq" 1e3 2e3 5e3 | tr -d '\r')
printf '%s\n' "$seq_scientific_out" > "$WORK_DIR/seq_scientific.out"
cat > "$WORK_DIR/seq_scientific.expected" <<'EOF'
1000
3000
5000
EOF
assert_files_equal "$WORK_DIR/seq_scientific.expected" "$WORK_DIR/seq_scientific.out" "seq did not parse scientific notation"

seq_big_out=$("${TEST_BIN_DIR}/seq" 999999999999999999999999999999 1 1000000000000000000000000000001 | tr -d '\r')
printf '%s\n' "$seq_big_out" > "$WORK_DIR/seq_big.out"
cat > "$WORK_DIR/seq_big.expected" <<'EOF'
999999999999999999999999999999
1000000000000000000000000000000
1000000000000000000000000000001
EOF
assert_files_equal "$WORK_DIR/seq_big.expected" "$WORK_DIR/seq_big.out" "seq did not handle large decimal arithmetic"

seq_exp_format_out=$("${TEST_BIN_DIR}/seq" -f '%.2e' 1000 1000 3000 | tr -d '\r')
printf '%s\n' "$seq_exp_format_out" > "$WORK_DIR/seq_exp_format.out"
cat > "$WORK_DIR/seq_exp_format.expected" <<'EOF'
1.00e+03
2.00e+03
3.00e+03
EOF
assert_files_equal "$WORK_DIR/seq_exp_format.expected" "$WORK_DIR/seq_exp_format.out" "seq did not support exponential format output"

seq_grouped_out=$("${TEST_BIN_DIR}/seq" -f "%'f" 1000 1000 3000 | tr -d '\r')
printf '%s\n' "$seq_grouped_out" > "$WORK_DIR/seq_grouped.out"
cat > "$WORK_DIR/seq_grouped.expected" <<'EOF'
1,000
2,000
3,000
EOF
assert_files_equal "$WORK_DIR/seq_grouped.expected" "$WORK_DIR/seq_grouped.out" "seq did not support grouped fixed formatting"

seq_signed_padded_out=$("${TEST_BIN_DIR}/seq" -s ',' -f '%+08.2f' 1 1 3 | tr -d '\r\n')
assert_text_equals "$seq_signed_padded_out" '+0001.00,+0002.00,+0003.00' "seq did not support signed zero-padded formatting"

"${TEST_BIN_DIR}/yes" ok | "${TEST_BIN_DIR}/head" -n 3 > "$WORK_DIR/yes.out"
printf 'ok\nok\nok\n' > "$WORK_DIR/yes.expected"
assert_files_equal "$WORK_DIR/yes.expected" "$WORK_DIR/yes.out" "yes did not repeat the requested token"

"$TEST_BIN_DIR/yes" a '' b | "$TEST_BIN_DIR/head" -n 4000 > "$WORK_DIR/yes-blocks"
awk 'BEGIN {for (i=0; i<4000; ++i) print "a  b"}' > "$WORK_DIR/yes-blocks.expected"
assert_files_equal "$WORK_DIR/yes-blocks.expected" "$WORK_DIR/yes-blocks" "yes split a repeated line across blocks"
long=$(printf '%09000d' 1)
"$TEST_BIN_DIR/yes" "$long" end | "$TEST_BIN_DIR/head" -n 2 > "$WORK_DIR/yes-long"
printf '%s end\n' "$long" "$long" > "$WORK_DIR/yes-long.expected"
assert_files_equal "$WORK_DIR/yes-long.expected" "$WORK_DIR/yes-long" "yes truncated an oversized line"
