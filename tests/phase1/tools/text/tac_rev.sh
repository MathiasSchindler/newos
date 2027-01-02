#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir tac_rev)

note "phase1 text: tac/rev"

cat > "$WORK_DIR/lines.txt" <<'EOF'
top
middle
bottom
EOF

"${TEST_BIN_DIR}/tac" "$WORK_DIR/lines.txt" > "$WORK_DIR/tac.out"
cat > "$WORK_DIR/tac.expected" <<'EOF'
bottom
middle
top
EOF
assert_files_equal "$WORK_DIR/tac.expected" "$WORK_DIR/tac.out" "tac did not reverse the line order"

awk 'BEGIN {for(i=0;i<65536;i++) printf "record-%010d\n",i}' > "$WORK_DIR/large"
awk 'BEGIN {for(i=65535;i>=0;i--) printf "record-%010d\n",i}' > "$WORK_DIR/reversed"
cat "$WORK_DIR/large" | "$TEST_BIN_DIR/tac" > "$WORK_DIR/large.out"
assert_files_equal "$WORK_DIR/reversed" "$WORK_DIR/large.out" "tac lost records beyond its old record or byte limit"
"$TEST_BIN_DIR/tac" "$WORK_DIR/large" > "$WORK_DIR/seek.out"
assert_files_equal "$WORK_DIR/reversed" "$WORK_DIR/seek.out" "seekable tac lost a split record"
printf 'left::%065535d::%0140000d::' 0 1 > "$WORK_DIR/blocks"
printf '%0140000d::%065535d::left::' 1 0 > "$WORK_DIR/blocks.expected"
"$TEST_BIN_DIR/tac" -s '::' < "$WORK_DIR/blocks" > "$WORK_DIR/blocks.out"
assert_files_equal "$WORK_DIR/blocks.expected" "$WORK_DIR/blocks.out" "tac lost a multi-block record"
printf 'first::%065535d' 0 > "$WORK_DIR/split-separator"
printf '%065535d::first' 0 > "$WORK_DIR/split-separator.expected"
"$TEST_BIN_DIR/tac" -s '::' "$WORK_DIR/split-separator" > "$WORK_DIR/split-separator.out"
assert_files_equal "$WORK_DIR/split-separator.expected" "$WORK_DIR/split-separator.out" "tac lost a separator crossing the reverse scan boundary"
printf 'a\n\nb' | "$TEST_BIN_DIR/tac" > "$WORK_DIR/partial"
printf 'b\na\n' > "$WORK_DIR/partial.expected"
assert_files_equal "$WORK_DIR/partial.expected" "$WORK_DIR/partial" "tac moved the final missing newline"

printf 'stressed\n' > "$WORK_DIR/rev.txt"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/rev.txt" > "$WORK_DIR/rev.out"
assert_line_equals "$WORK_DIR/rev.out" 'desserts' "rev did not reverse the characters in the line"

printf 'äö🙂\n' > "$WORK_DIR/unicode_rev.txt"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/unicode_rev.txt" > "$WORK_DIR/unicode_rev.out"
assert_line_equals "$WORK_DIR/unicode_rev.out" '🙂öä' "rev did not preserve UTF-8 characters while reversing"

printf 'AéB\nA👍🏽B\nA🇩🇪B\nA👩‍💻B\n' > "$WORK_DIR/grapheme_rev.txt"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/grapheme_rev.txt" > "$WORK_DIR/grapheme_rev.out"
printf 'BéA\nB👍🏽A\nB🇩🇪A\nB👩‍💻A\n' > "$WORK_DIR/grapheme_rev.expected"
assert_files_equal "$WORK_DIR/grapheme_rev.expected" "$WORK_DIR/grapheme_rev.out" "rev split an extended grapheme cluster"

printf 'a\314\210b\n' > "$WORK_DIR/combining_rev.txt"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/combining_rev.txt" > "$WORK_DIR/combining_rev.out"
printf 'ba\314\210\n' > "$WORK_DIR/combining_rev.expected"
assert_files_equal "$WORK_DIR/combining_rev.expected" "$WORK_DIR/combining_rev.out" "rev did not keep combining marks with their base character"

printf 'ab\033[31m\n' > "$WORK_DIR/escape_rev.txt"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/escape_rev.txt" > "$WORK_DIR/escape_rev.out"
printf '\033[31mba\n' > "$WORK_DIR/escape_rev.expected"
assert_files_equal "$WORK_DIR/escape_rev.expected" "$WORK_DIR/escape_rev.out" "rev split or byte-reversed an ANSI escape sequence"

printf 'ab\0cd\0' > "$WORK_DIR/nul_rev.txt"
"${TEST_BIN_DIR}/rev" -0 "$WORK_DIR/nul_rev.txt" > "$WORK_DIR/nul_rev.out"
printf 'ba\0dc\0' > "$WORK_DIR/nul_rev.expected"
assert_files_equal "$WORK_DIR/nul_rev.expected" "$WORK_DIR/nul_rev.out" "rev -0 did not reverse NUL-delimited records"

printf '%05000dZ\n' 0 > "$WORK_DIR/long_rev.txt"
printf 'Z%05000d\n' 0 > "$WORK_DIR/long_rev.expected"
"${TEST_BIN_DIR}/rev" "$WORK_DIR/long_rev.txt" > "$WORK_DIR/long_rev.out"
assert_files_equal "$WORK_DIR/long_rev.expected" "$WORK_DIR/long_rev.out" "rev did not handle records longer than the old 4096-byte buffer"

rev="$TEST_BIN_DIR/rev"
printf 'A\033]0;title\033\\B\nC\033]8;;url\007D\n\nlast' | "$rev" > "$WORK_DIR/control.out"
printf 'B\033]0;title\033\\A\nD\033]8;;url\007C\n\ntsal' > "$WORK_DIR/control.expected"
assert_files_equal "$WORK_DIR/control.expected" "$WORK_DIR/control.out" "rev split an OSC sequence or added a final newline"
printf 'a\000b\nc\377d\n' | "$rev" > "$WORK_DIR/bytes.out"
printf 'b\000a\nd\377c\n' > "$WORK_DIR/bytes.expected"
assert_files_equal "$WORK_DIR/bytes.expected" "$WORK_DIR/bytes.out" "rev dropped embedded NUL or invalid UTF-8"
printf '%016383dAe\314\201%070000dZ' 0 0 | "$rev" > "$WORK_DIR/big.out"
printf 'Z%070000de\314\201A%016383d' 0 0 > "$WORK_DIR/big.expected"
assert_files_equal "$WORK_DIR/big.expected" "$WORK_DIR/big.out" "rev lost a long unterminated record or combining mark"
printf 'A\r\nB\000\000C' | "$rev" -0 > "$WORK_DIR/crlf.out"
printf 'B\r\nA\000\000C' > "$WORK_DIR/crlf.expected"
assert_files_equal "$WORK_DIR/crlf.expected" "$WORK_DIR/crlf.out" "rev -0 split CRLF or lost an empty record"
if "$rev" < "$WORK_DIR/long_rev.txt" 1<&0 2> "$WORK_DIR/write.err"; then fail "rev ignored write failure"; fi
assert_file_contains "$WORK_DIR/write.err" 'write error' "rev misreported write failure"

printf 'red::green::blue' | "${TEST_BIN_DIR}/tac" -s '::' > "$WORK_DIR/tac_sep.out"
printf 'blue::green::red' > "$WORK_DIR/tac_sep.expected"
assert_files_equal "$WORK_DIR/tac_sep.expected" "$WORK_DIR/tac_sep.out" "tac -s did not reverse custom-delimited records"
