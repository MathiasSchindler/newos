#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir cut)

note "phase1 text: cut"

printf 'left:middle:right\n' > "$WORK_DIR/fields.txt"
"${TEST_BIN_DIR}/cut" -d : -f 2 "$WORK_DIR/fields.txt" > "$WORK_DIR/field.out"
assert_line_equals "$WORK_DIR/field.out" 'middle' "cut -d/-f selected the wrong field"

printf 'ABCDE\n' > "$WORK_DIR/chars.txt"
"${TEST_BIN_DIR}/cut" -c 2-4 "$WORK_DIR/chars.txt" > "$WORK_DIR/chars.out"
assert_line_equals "$WORK_DIR/chars.out" 'BCD' "cut -c selected the wrong character range"

printf 'name:role:team\nAda:Eng:Kernel\nBob:Ops:Infra\n' > "$WORK_DIR/fields_more.txt"
"${TEST_BIN_DIR}/cut" -d ':' -f 1,3 "$WORK_DIR/fields_more.txt" > "$WORK_DIR/fields_more.out"
printf 'name:team\nAda:Kernel\nBob:Infra\n' > "$WORK_DIR/fields_more.expected"
assert_files_equal "$WORK_DIR/fields_more.expected" "$WORK_DIR/fields_more.out" "cut -f selected the wrong fields"

"${TEST_BIN_DIR}/cut" --complement -d ':' -f 2 "$WORK_DIR/fields_more.txt" > "$WORK_DIR/complement.out"
assert_files_equal "$WORK_DIR/fields_more.expected" "$WORK_DIR/complement.out" "cut --complement returned the wrong columns"

printf 'ÄÖ🙂Z\n' > "$WORK_DIR/unicode.txt"
"${TEST_BIN_DIR}/cut" -c 2-3 "$WORK_DIR/unicode.txt" > "$WORK_DIR/unicode.out"
assert_line_equals "$WORK_DIR/unicode.out" 'Ö🙂' "cut did not select Unicode character positions correctly"

printf 'Aé👍🏽👩‍💻Z\n' > "$WORK_DIR/graphemes.txt"
"${TEST_BIN_DIR}/cut" -c 2-4 "$WORK_DIR/graphemes.txt" > "$WORK_DIR/graphemes.out"
printf 'é👍🏽👩‍💻\n' > "$WORK_DIR/graphemes.expected"
assert_files_equal "$WORK_DIR/graphemes.expected" "$WORK_DIR/graphemes.out" "cut -c split an extended grapheme cluster"

many_ranges=''
i=1
while [ "$i" -le 40 ]; do
	if [ -n "$many_ranges" ]; then
		many_ranges="$many_ranges,"
	fi
	many_ranges="$many_ranges$i"
	i=$((i + 1))
done
printf 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMN\n' > "$WORK_DIR/many_ranges.txt"
"${TEST_BIN_DIR}/cut" -c "$many_ranges" "$WORK_DIR/many_ranges.txt" > "$WORK_DIR/many_ranges.out"
assert_files_equal "$WORK_DIR/many_ranges.txt" "$WORK_DIR/many_ranges.out" "cut should accept more than 32 ranges"

printf '%09000dZ\n' 0 > "$WORK_DIR/long_line.txt"
"${TEST_BIN_DIR}/cut" -c 9001 "$WORK_DIR/long_line.txt" > "$WORK_DIR/long_line.out"
assert_line_equals "$WORK_DIR/long_line.out" 'Z' "cut should handle records longer than 8192 bytes"

printf 'one:two\0alpha:beta\0' > "$WORK_DIR/nul_fields.txt"
"${TEST_BIN_DIR}/cut" -z -d ':' -f 2 "$WORK_DIR/nul_fields.txt" > "$WORK_DIR/nul_fields.out"
printf 'two\0beta\0' > "$WORK_DIR/nul_fields.expected"
assert_files_equal "$WORK_DIR/nul_fields.expected" "$WORK_DIR/nul_fields.out" "cut -z did not use NUL-terminated records"

printf '%08191d::skip:%017000d:\n::skip::' 0 0 > "$WORK_DIR/split-fields"
"$TEST_BIN_DIR/cut" -f 1,2,4,5 -d : "$WORK_DIR/split-fields" > "$WORK_DIR/split.out"
printf '%08191d::%017000d:\n:::' 0 0 > "$WORK_DIR/split.expected"
assert_files_equal "$WORK_DIR/split.expected" "$WORK_DIR/split.out" "cut lost split, empty or unterminated fields"
if "$TEST_BIN_DIR/cut" -f 1 < "$WORK_DIR/fields.txt" 1<&0 2> "$WORK_DIR/write.err"; then
    fail "cut ignored an output flush failure"
fi
assert_file_contains "$WORK_DIR/write.err" 'I/O error' "cut did not report an output failure"

printf 'ÄÖ\n' > "$WORK_DIR/byte_mode.txt"
"${TEST_BIN_DIR}/cut" -b 1 "$WORK_DIR/byte_mode.txt" > "$WORK_DIR/byte_mode.out"
printf '\303\n' > "$WORK_DIR/byte_mode.expected"
assert_files_equal "$WORK_DIR/byte_mode.expected" "$WORK_DIR/byte_mode.out" "cut -b should operate on bytes, not UTF-8 characters"

printf '%08191déZ\n' 0 > "$WORK_DIR/boundary"
"$TEST_BIN_DIR/cut" -c 8192 < "$WORK_DIR/boundary" > "$WORK_DIR/boundary.out"
assert_line_equals "$WORK_DIR/boundary.out" 'é' "cut separated a combining mark from the preceding chunk"
printf '%08191d👍🏽x\n' 0 | "$TEST_BIN_DIR/cut" -c 8192 > "$WORK_DIR/boundary.out"
assert_line_equals "$WORK_DIR/boundary.out" '👍🏽' "cut split a multibyte grapheme across reads"
printf '\342\200\215aX\nZ\342\200\215aX\n' | "$TEST_BIN_DIR/cut" -c 1 > "$WORK_DIR/joiner.out"
printf '\342\200\215\nZ\342\200\215a\n' > "$WORK_DIR/joiner.expected"
assert_files_equal "$WORK_DIR/joiner.expected" "$WORK_DIR/joiner.out" "cut confused leading and embedded joiners"
printf '%08191d\r\nx\0%015dé👩‍💻\0' 0 0 > "$WORK_DIR/record-boundaries"
"$TEST_BIN_DIR/cut" -z -c 16-17,8192 < "$WORK_DIR/record-boundaries" > "$WORK_DIR/record-boundaries.out"
printf '00\r\n\0é👩‍💻\0' > "$WORK_DIR/record-boundaries.expected"
assert_files_equal "$WORK_DIR/record-boundaries.expected" "$WORK_DIR/record-boundaries.out" "cut -z split CRLF or a grapheme at an ASCII scan boundary"
for mode in -b -c; do
    printf 'abcdefghijk\n' | "$TEST_BIN_DIR/cut" "$mode" 9-,4-6,2-4,5 --complement > "$WORK_DIR/gaps"
    assert_line_equals "$WORK_DIR/gaps" 'agh' "cut $mode mishandled unsorted overlapping ranges"
done
