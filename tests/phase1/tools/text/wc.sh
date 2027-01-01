#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir wc)

note "phase1 text: wc"

printf 'one two\nthree\n' > "$WORK_DIR/input.txt"

set -- $("${TEST_BIN_DIR}/wc" -lwc "$WORK_DIR/input.txt")
assert_text_equals "$1" '2' "wc -l reported the wrong number of lines"
assert_text_equals "$2" '3' "wc -w reported the wrong number of words"
assert_text_equals "$3" '14' "wc -c reported the wrong number of bytes"

wc_selected=$(printf 'one two\nthree\n' | "${TEST_BIN_DIR}/wc" -lw | tr -d '\r\n')
assert_text_equals "$wc_selected" '2 3' "wc -lw returned the wrong selective counts"

wc_chars=$(printf 'caf\303\251\n' | "${TEST_BIN_DIR}/wc" -m | tr -d ' \r\n')
assert_text_equals "$wc_chars" '5' "wc -m should count characters rather than bytes"

wc_width=$(printf 'ab\tc\nwide\n' | "${TEST_BIN_DIR}/wc" -L | tr -d ' \r\n')
assert_text_equals "$wc_width" '9' "wc -L should report the maximum display width"

wc_ansi_width=$(printf '\033[31mred\033[0m\n' | "${TEST_BIN_DIR}/wc" -L | tr -d ' \r\n')
assert_text_equals "$wc_ansi_width" '3' "wc -L should ignore ANSI escape sequences when measuring display width"

printf '界界\n' > "$WORK_DIR/unicode_width.txt"
"${TEST_BIN_DIR}/wc" -L "$WORK_DIR/unicode_width.txt" > "$WORK_DIR/unicode_width.out"
unicode_width=$(awk '{print $1}' "$WORK_DIR/unicode_width.out" | tr -d '\r\n ')
assert_text_equals "$unicode_width" '4' "wc did not account for wide Unicode characters in line width"

printf 'éx\n' > "$WORK_DIR/combining_width.txt"
"${TEST_BIN_DIR}/wc" -L "$WORK_DIR/combining_width.txt" > "$WORK_DIR/combining_width.out"
combining_width=$(awk '{print $1}' "$WORK_DIR/combining_width.out" | tr -d '\r\n ')
assert_text_equals "$combining_width" '2' "wc counted a combining mark as an extra display column"

printf '👍🏽x\n' > "$WORK_DIR/emoji_modifier_width.txt"
"${TEST_BIN_DIR}/wc" -L "$WORK_DIR/emoji_modifier_width.txt" > "$WORK_DIR/emoji_modifier_width.out"
emoji_modifier_width=$(awk '{print $1}' "$WORK_DIR/emoji_modifier_width.out" | tr -d '\r\n ')
assert_text_equals "$emoji_modifier_width" '3' "wc counted an emoji skin-tone modifier as a separate display cell"

printf '👩‍💻x\n' > "$WORK_DIR/zwj_width.txt"
"${TEST_BIN_DIR}/wc" -L "$WORK_DIR/zwj_width.txt" > "$WORK_DIR/zwj_width.out"
zwj_width=$(awk '{print $1}' "$WORK_DIR/zwj_width.out" | tr -d '\r\n ')
assert_text_equals "$zwj_width" '3' "wc counted members of a ZWJ grapheme as separate display cells"

printf '·x\n' > "$WORK_DIR/ambiguous_width.txt"
NEWOS_AMBIGUOUS_WIDTH=2 "${TEST_BIN_DIR}/wc" -L "$WORK_DIR/ambiguous_width.txt" > "$WORK_DIR/ambiguous_width.out"
ambiguous_width=$(awk '{print $1}' "$WORK_DIR/ambiguous_width.out" | tr -d '\r\n ')
assert_text_equals "$ambiguous_width" '3' "wc did not honor wide East Asian Ambiguous characters"

wc_bin="$TEST_BIN_DIR/wc"
peak=$(printf 'abcde\r\nab\rc\n' | "$wc_bin" -L)
assert_text_equals "$peak" '5' "wc -L lost the peak width before a carriage return"
peak=$(printf '123\t\b\b' | "$wc_bin" --max-line-length)
assert_text_equals "$peak" '8' "wc -L lost the peak width before backspacing at EOF"

printf '\033]0;美\302\240好\007x\n' > "$WORK_DIR/title"
counts=$("$wc_bin" -lwmcL < "$WORK_DIR/title")
assert_text_equals "$counts" '1 2 10 15 1' "wc counted title bytes as characters or ignored Unicode whitespace"
counts=$("$wc_bin" --chars --lines --words --bytes < "$WORK_DIR/title")
assert_text_equals "$counts" '1 2 10 15' "wc text counts depended on whether width was requested"

# Split the OSC terminator and a UTF-8 sequence over separate 64 KiB reads.
printf '\033]%065533d\033\\ok\n' 0 > "$WORK_DIR/long-osc"
counts=$("$wc_bin" -lwmcL < "$WORK_DIR/long-osc")
assert_text_equals "$counts" '1 1 65540 65540 2' "wc failed to carry a long ANSI title across reads"
printf '%065535d\302\240x\n' 0 > "$WORK_DIR/split-space"
counts=$("$wc_bin" -lwmcL < "$WORK_DIR/split-space")
assert_text_equals "$counts" '1 2 65538 65539 65537' "wc lost a split UTF-8 space"
counts=$("$wc_bin" -lwmc < "$WORK_DIR/split-space")
assert_text_equals "$counts" '1 2 65538 65539' "wc bulk ASCII and Unicode word counts disagreed"
counts=$(printf 'x\000\360\237\221' | "$wc_bin" -lwmcL)
assert_text_equals "$counts" '0 1 5 5 4' "wc lost NUL or incomplete UTF-8 bytes at EOF"
printf '%065535d\342\200\215界x' 0 > "$WORK_DIR/split-joiner"
width=$("$wc_bin" -L < "$WORK_DIR/split-joiner")
assert_text_equals "$width" '65537' "wc discarded the open ASCII cluster before a split joiner"

printf '%065536d%065536d last' 0 0 > "$WORK_DIR/word"
counts=$("$wc_bin" -lwmc < "$WORK_DIR/word")
assert_text_equals "$counts" '0 2 131077 131077' "wc split a word at a block boundary"
bytes=$("$wc_bin" -c < "$WORK_DIR/word")
assert_text_equals "$bytes" '131077' "wc -c did not account for the seekable remainder"
bytes=$(cat "$WORK_DIR/word" | "$wc_bin" -c)
assert_text_equals "$bytes" '131077' "wc -c did not consume a pipe through EOF"
printf '%065536d' 0 | tr 0 '\n' | "$wc_bin" -l > "$WORK_DIR/all-lines"
assert_file_contains "$WORK_DIR/all-lines" '^65536$' "wc -l overflowed a full newline block"
counts=$(printf '\n%014d\n\n\000\nend' 0 | "$wc_bin" -lc)
assert_text_equals "$counts" '4 22' "wc -lc missed a newline in a vector or its trailing bytes"

printf 'ab\r\n' | "$wc_bin" --json -c - "$WORK_DIR/title" > "$WORK_DIR/events"
assert_file_contains "$WORK_DIR/events" '"file":null,"lines":1,"words":1,"chars":4,"bytes":4,"max_line_length":2' \
    "wc --json did not report all counters for explicit stdin"
assert_file_contains "$WORK_DIR/events" '"file":"total","lines":2,"words":3,"chars":14,"bytes":19,"max_line_length":2' \
    "wc --json totals did not preserve the maximum display width"
for mode in -c --json; do
    if "$wc_bin" "$mode" < "$WORK_DIR/input.txt" 1<&0 2> "$WORK_DIR/write.err"; then
        fail "wc $mode ignored a write failure"
    fi
    assert_file_contains "$WORK_DIR/write.err" 'write error' "wc did not diagnose an output error"
done
