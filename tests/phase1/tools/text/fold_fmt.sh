#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir fold_fmt)

note "phase1 text: fold/fmt"

printf 'abcd1234\n' > "$WORK_DIR/fold.txt"
"${TEST_BIN_DIR}/fold" -w 4 "$WORK_DIR/fold.txt" > "$WORK_DIR/fold.out"
printf 'abcd\n1234\n' > "$WORK_DIR/fold.expected"
assert_files_equal "$WORK_DIR/fold.expected" "$WORK_DIR/fold.out" "fold did not wrap at the requested width"

printf 'a\tb界cd\n12345678\tX' | "$TEST_BIN_DIR/fold" -w 8 > "$WORK_DIR/mixed.out"
printf 'a\t\nb界cd\n12345678\n\t\nX' > "$WORK_DIR/mixed.expected"
assert_files_equal "$WORK_DIR/mixed.expected" "$WORK_DIR/mixed.out" "fold lost column state across tabs and wide text"
printf '%020000dX' 0 | "$TEST_BIN_DIR/fold" -w 20000 > "$WORK_DIR/wide.out"
printf '%020000d\nX' 0 > "$WORK_DIR/wide.expected"
assert_files_equal "$WORK_DIR/wide.expected" "$WORK_DIR/wide.out" "fold dropped text beyond its initial line buffer"

printf 'foo bar baz\n' > "$WORK_DIR/fmt.txt"
"${TEST_BIN_DIR}/fmt" -w 6 "$WORK_DIR/fmt.txt" > "$WORK_DIR/fmt.out"
printf 'foo\nbar\nbaz\n' > "$WORK_DIR/fmt.expected"
assert_files_equal "$WORK_DIR/fmt.expected" "$WORK_DIR/fmt.out" "fmt did not reflow the line into the requested width"

for width_arg in -w6 --width=6; do
    "${TEST_BIN_DIR}/fmt" "$width_arg" "$WORK_DIR/fmt.txt" > "$WORK_DIR/fmt_attached.out"
    assert_files_equal "$WORK_DIR/fmt.expected" "$WORK_DIR/fmt_attached.out" "fmt attached width changed output"
done
"${TEST_BIN_DIR}/fmt" -w6 --prefix= "$WORK_DIR/fmt.txt" > "$WORK_DIR/fmt_empty_prefix.out"
assert_files_equal "$WORK_DIR/fmt.expected" "$WORK_DIR/fmt_empty_prefix.out" "fmt did not preserve an empty attached prefix"
for invalid_width in --width= --widthmore=6; do
    if "${TEST_BIN_DIR}/fmt" "$invalid_width" "$WORK_DIR/fmt.txt" > "$WORK_DIR/fmt_invalid.out" 2> "$WORK_DIR/fmt_invalid.err"; then
        fail "fmt accepted an invalid attached width"
    fi
    assert_file_contains "$WORK_DIR/fmt_invalid.err" 'Usage:' "fmt did not diagnose an invalid attached width"
done

printf '# foo bar baz\nplain text\n' > "$WORK_DIR/fmt_prefix.txt"
"${TEST_BIN_DIR}/fmt" -w6 -p '#' "$WORK_DIR/fmt_prefix.txt" > "$WORK_DIR/fmt_prefix.expected"
for prefix_arg in '-p#' '--prefix=#'; do
    "${TEST_BIN_DIR}/fmt" -w6 "$prefix_arg" "$WORK_DIR/fmt_prefix.txt" > "$WORK_DIR/fmt_prefix.out"
    assert_files_equal "$WORK_DIR/fmt_prefix.expected" "$WORK_DIR/fmt_prefix.out" "fmt attached prefix changed output"
done

printf '界界界a\n' > "$WORK_DIR/fold_unicode.txt"
"${TEST_BIN_DIR}/fold" -w 6 "$WORK_DIR/fold_unicode.txt" > "$WORK_DIR/fold_unicode.out"
assert_file_contains "$WORK_DIR/fold_unicode.out" '^界界界$' "fold did not wrap on Unicode display-width boundaries"
assert_file_contains "$WORK_DIR/fold_unicode.out" '^a$' "fold did not preserve the trailing character after Unicode wrapping"

printf '🥹a\n' > "$WORK_DIR/fold_emoji.txt"
"${TEST_BIN_DIR}/fold" -w 2 "$WORK_DIR/fold_emoji.txt" > "$WORK_DIR/fold_emoji.out"
assert_file_contains "$WORK_DIR/fold_emoji.out" '^🥹$' "fold did not treat newer emoji as wide"
assert_file_contains "$WORK_DIR/fold_emoji.out" '^a$' "fold did not preserve text after newer emoji wrapping"

printf '👍🏽a\n' > "$WORK_DIR/fold_emoji_modifier.txt"
"${TEST_BIN_DIR}/fold" -w 2 "$WORK_DIR/fold_emoji_modifier.txt" > "$WORK_DIR/fold_emoji_modifier.out"
assert_file_contains "$WORK_DIR/fold_emoji_modifier.out" '^👍🏽$' "fold counted an emoji skin-tone modifier as a separate display cell"
assert_file_contains "$WORK_DIR/fold_emoji_modifier.out" '^a$' "fold did not preserve text after emoji skin-tone wrapping"

printf '\033[31mred\033[0mblue\n' > "$WORK_DIR/fold_ansi.txt"
"${TEST_BIN_DIR}/fold" -w 3 "$WORK_DIR/fold_ansi.txt" > "$WORK_DIR/fold_ansi.out"
printf '\033[31mred\033[0m\nblu\ne\n' > "$WORK_DIR/fold_ansi.expected"
assert_files_equal "$WORK_DIR/fold_ansi.expected" "$WORK_DIR/fold_ansi.out" "fold counted ANSI escape sequences toward display width"

printf 'aa　bb\n' > "$WORK_DIR/fold_unicode_space.txt"
"${TEST_BIN_DIR}/fold" -s -w 4 "$WORK_DIR/fold_unicode_space.txt" > "$WORK_DIR/fold_unicode_space.out"
printf 'aa　\nbb\n' > "$WORK_DIR/fold_unicode_space.expected"
assert_files_equal "$WORK_DIR/fold_unicode_space.expected" "$WORK_DIR/fold_unicode_space.out" "fold -s did not break on Unicode whitespace"

printf 'éé\n' > "$WORK_DIR/fold_byte.txt"
"${TEST_BIN_DIR}/fold" -b -w 3 "$WORK_DIR/fold_byte.txt" > "$WORK_DIR/fold_byte.out"
byte_lines=$("${TEST_BIN_DIR}/wc" -l "$WORK_DIR/fold_byte.out" | "${TEST_BIN_DIR}/awk" '{print $1}')
assert_text_equals "$byte_lines" '2' "fold -b did not count raw bytes"

printf 'äö aa\n' > "$WORK_DIR/fmt_unicode.txt"
"${TEST_BIN_DIR}/fmt" -w 5 "$WORK_DIR/fmt_unicode.txt" > "$WORK_DIR/fmt_unicode.out"
assert_file_contains "$WORK_DIR/fmt_unicode.out" '^äö aa$' "fmt did not keep a Unicode-width-fitting line intact"

printf 'Aé👩‍💻B\n' > "$WORK_DIR/fold_grapheme.txt"
"${TEST_BIN_DIR}/fold" -c -w 2 "$WORK_DIR/fold_grapheme.txt" > "$WORK_DIR/fold_grapheme.out"
printf 'Aé\n👩‍💻B\n' > "$WORK_DIR/fold_grapheme.expected"
assert_files_equal "$WORK_DIR/fold_grapheme.expected" "$WORK_DIR/fold_grapheme.out" "fold -c split an extended grapheme cluster"

printf '·x\n' > "$WORK_DIR/fold_ambiguous.txt"
NEWOS_AMBIGUOUS_WIDTH=2 "${TEST_BIN_DIR}/fold" -w 2 "$WORK_DIR/fold_ambiguous.txt" > "$WORK_DIR/fold_ambiguous.out"
printf '·\nx\n' > "$WORK_DIR/fold_ambiguous.expected"
assert_files_equal "$WORK_DIR/fold_ambiguous.expected" "$WORK_DIR/fold_ambiguous.out" "fold did not honor wide East Asian Ambiguous characters"
