#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir head_tail)

note "phase1 text: head/tail"

printf 'alpha\nbeta\ngamma\n' > "$WORK_DIR/input.txt"

"${TEST_BIN_DIR}/head" -n 2 "$WORK_DIR/input.txt" > "$WORK_DIR/head.out"
printf 'alpha\nbeta\n' > "$WORK_DIR/head.expected"
assert_files_equal "$WORK_DIR/head.expected" "$WORK_DIR/head.out" "head -n returned the wrong leading lines"
{ "$TEST_BIN_DIR/head" -n 1; "$TEST_BIN_DIR/head" -n 2; } < "$WORK_DIR/input.txt" > "$WORK_DIR/consecutive"
assert_files_equal "$WORK_DIR/input.txt" "$WORK_DIR/consecutive" "head consumed unread lines on a seekable descriptor"

"${TEST_BIN_DIR}/tail" -n 2 "$WORK_DIR/input.txt" > "$WORK_DIR/tail.out"
printf 'beta\ngamma\n' > "$WORK_DIR/tail.expected"
assert_files_equal "$WORK_DIR/tail.expected" "$WORK_DIR/tail.out" "tail -n returned the wrong trailing lines"

awk 'BEGIN {for (i=0;i<12000;i++) printf "%07d\n",i}' > "$WORK_DIR/large"
awk 'NR<=8193' "$WORK_DIR/large" > "$WORK_DIR/first"
cat "$WORK_DIR/large" | "$TEST_BIN_DIR/head" -n 8193 > "$WORK_DIR/first.out"
assert_files_equal "$WORK_DIR/first" "$WORK_DIR/first.out" "head missed the first newline after a block boundary"
awk 'NR>2000' "$WORK_DIR/large" > "$WORK_DIR/last"
"$TEST_BIN_DIR/tail" -n 10000 < "$WORK_DIR/large" > "$WORK_DIR/redirect"
cat "$WORK_DIR/large" | "$TEST_BIN_DIR/tail" -n 10000 - > "$WORK_DIR/pipe"
assert_files_equal "$WORK_DIR/last" "$WORK_DIR/redirect" "tail truncated redirected input at 64 KiB"
assert_files_equal "$WORK_DIR/last" "$WORK_DIR/pipe" "tail truncated piped lines at 64 KiB"
cat "$WORK_DIR/large" | "$TEST_BIN_DIR/tail" -c 80000 > "$WORK_DIR/pipe"
assert_files_equal "$WORK_DIR/last" "$WORK_DIR/pipe" "tail truncated piped bytes at 64 KiB"
printf '%090000d' 0 > "$WORK_DIR/partial"
{ printf 'skip\n'; cat "$WORK_DIR/partial"; } | "$TEST_BIN_DIR/tail" -n 1 > "$WORK_DIR/pipe"
assert_files_equal "$WORK_DIR/partial" "$WORK_DIR/pipe" "tail lost the start of a long unterminated line"
{ read -r first; "$TEST_BIN_DIR/tail" -n 10; } < "$WORK_DIR/input.txt" > "$WORK_DIR/position"
assert_files_equal "$WORK_DIR/tail.expected" "$WORK_DIR/position" "tail rewound past the original input position"

printf 'abcdef12345' > "$WORK_DIR/bytes.txt"
head_bytes=$("${TEST_BIN_DIR}/head" -c 5 "$WORK_DIR/bytes.txt" | tr -d '\r\n')
assert_text_equals "$head_bytes" 'abcde' "head -c returned the wrong leading bytes"
tail_bytes=$("${TEST_BIN_DIR}/tail" -c 5 "$WORK_DIR/bytes.txt" | tr -d '\r\n')
assert_text_equals "$tail_bytes" '12345' "tail -c returned the wrong trailing bytes"

"${TEST_BIN_DIR}/head" -n +3 "$WORK_DIR/input.txt" > "$WORK_DIR/head_plus.out"
printf 'gamma\n' > "$WORK_DIR/head_plus.expected"
assert_files_equal "$WORK_DIR/head_plus.expected" "$WORK_DIR/head_plus.out" "head -n +N did not start at the requested line"

"${TEST_BIN_DIR}/tail" -v "$WORK_DIR/input.txt" > "$WORK_DIR/tail_v.out"
assert_file_contains "$WORK_DIR/tail_v.out" '^==> .*input.txt <==$' "tail -v should force a file header"
