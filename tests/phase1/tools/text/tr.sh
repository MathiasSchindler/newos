#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir tr)

note "phase1 text: tr"

printf 'abba cab\n' > "$WORK_DIR/input.txt"
"${TEST_BIN_DIR}/tr" 'ab' 'AB' < "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"
printf 'ABBA cAB\n' > "$WORK_DIR/expected.txt"
assert_files_equal "$WORK_DIR/expected.txt" "$WORK_DIR/out.txt" "tr did not translate characters one-for-one"

printf 'éø\n' > "$WORK_DIR/unicode.txt"
LC_ALL=en_US.UTF-8 "${TEST_BIN_DIR}/tr" 'éø' 'ab' < "$WORK_DIR/unicode.txt" > "$WORK_DIR/unicode.out"
assert_file_contains "$WORK_DIR/unicode.out" '^ab$' "tr did not translate Unicode characters as whole code points"

tr_delete=$(printf 'a1b22c333\n' | "${TEST_BIN_DIR}/tr" -d '0-9' | tr -d '\r\n')
assert_text_equals "$tr_delete" 'abc' "tr -d did not delete the requested range"

tr_squeeze=$(printf 'aa   bb    cc\n' | "${TEST_BIN_DIR}/tr" -s ' ' | tr -d '\r\n')
assert_text_equals "$tr_squeeze" 'aa bb cc' "tr -s did not squeeze repeated characters"

tr_class_upper=$(printf 'mixed Case 42\n' | "${TEST_BIN_DIR}/tr" '[:lower:]' '[:upper:]' | tr -d '\r\n')
assert_text_equals "$tr_class_upper" 'MIXED CASE 42' "tr class-based translation failed"

printf '\000a\377\200' > "$WORK_DIR/raw"
printf '\220a\377\200' > "$WORK_DIR/raw.expected"
LC_ALL=C LC_CTYPE=en_US.UTF-8 "$TEST_BIN_DIR/tr" '\000' '\220' < "$WORK_DIR/raw" > "$WORK_DIR/bytes"
assert_files_equal "$WORK_DIR/raw.expected" "$WORK_DIR/bytes" "tr converted C-locale bytes to UTF-8"
LC_ALL= LC_CTYPE=POSIX "$TEST_BIN_DIR/tr" -d z < "$WORK_DIR/raw" > "$WORK_DIR/bytes"
assert_files_equal "$WORK_DIR/raw" "$WORK_DIR/bytes" "tr did not preserve unchanged binary data"
printf '%065536d11112222' 0 | LC_ALL=C "$TEST_BIN_DIR/tr" -s '012' > "$WORK_DIR/squeezed"
assert_text_equals "$(cat "$WORK_DIR/squeezed")" 012 "tr truncated the squeeze set"
printf '000011' | LC_ALL=C "$TEST_BIN_DIR/tr" -s '01' 'ab' > "$WORK_DIR/squeezed"
assert_text_equals "$(cat "$WORK_DIR/squeezed")" ab "tr did not squeeze after translation"
if "$TEST_BIN_DIR/tr" -d "$(printf '%0513d' 1)" </dev/null 2>/dev/null; then fail "tr accepted an oversized set"; fi
