#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir nl)

note "phase1 text: nl"

printf 'first\n\nthird\n' > "$WORK_DIR/input.txt"
"${TEST_BIN_DIR}/nl" -ba "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"

assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*1[[:space:]]first$' "nl did not number the first line"
assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*2[[:space:]]*$' "nl -ba did not number the blank line"
assert_file_contains "$WORK_DIR/out.txt" '^[[:space:]]*3[[:space:]]third$' "nl did not number the final line"

"${TEST_BIN_DIR}/nl" -ba -v 10 -i 5 -w 2 -s ': ' "$WORK_DIR/input.txt" > "$WORK_DIR/options.out"
assert_file_contains "$WORK_DIR/options.out" '^10: first$' "nl did not honor the starting number and separator"
assert_file_contains "$WORK_DIR/options.out" '^15: $' "nl did not increment over a blank line"

printf 'last\n\\:' | "$TEST_BIN_DIR/nl" -n ln -w 3 > "$WORK_DIR/marker.out"
printf '1  \tlast\n' > "$WORK_DIR/marker.expected"
assert_files_equal "$WORK_DIR/marker.expected" "$WORK_DIR/marker.out" "nl lost output before a final section marker"
