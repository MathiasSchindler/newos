#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir column)

note "phase1 text: column"

printf 'a 1\nlong 22\n' > "$WORK_DIR/input.txt"
"${TEST_BIN_DIR}/column" -t "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"
printf 'a     1\nlong  22\n' > "$WORK_DIR/expected.txt"
assert_files_equal "$WORK_DIR/expected.txt" "$WORK_DIR/out.txt" "column -t did not align the table cells cleanly"

printf '界 a\nxx bb\n' > "$WORK_DIR/unicode.txt"
"${TEST_BIN_DIR}/column" -t "$WORK_DIR/unicode.txt" > "$WORK_DIR/unicode.out"
assert_file_contains "$WORK_DIR/unicode.out" '^界  a$' "column did not align wide Unicode cells correctly"
assert_file_contains "$WORK_DIR/unicode.out" '^xx  bb$' "column did not preserve aligned output for ASCII rows"

printf '· a\nxx b\n' > "$WORK_DIR/ambiguous.txt"
NEWOS_AMBIGUOUS_WIDTH=2 "${TEST_BIN_DIR}/column" -t "$WORK_DIR/ambiguous.txt" > "$WORK_DIR/ambiguous.out"
assert_file_contains "$WORK_DIR/ambiguous.out" '^·  a$' "column did not honor wide East Asian Ambiguous characters"
assert_file_contains "$WORK_DIR/ambiguous.out" '^xx  b$' "column wide ambiguous mode misaligned ASCII cells"

printf 'é a\nxx bb\n' > "$WORK_DIR/combining.txt"
"${TEST_BIN_DIR}/column" -t "$WORK_DIR/combining.txt" > "$WORK_DIR/combining.out"
assert_file_contains "$WORK_DIR/combining.out" '^é   a$' "column counted a combining mark as visible width"
assert_file_contains "$WORK_DIR/combining.out" '^xx  bb$' "column did not preserve ASCII alignment with combining input"

printf '\033[31mred\033[0m a\nplain bb\n' > "$WORK_DIR/ansi.txt"
"${TEST_BIN_DIR}/column" -t "$WORK_DIR/ansi.txt" > "$WORK_DIR/ansi.out"
printf '\033[31mred\033[0m    a\nplain  bb\n' > "$WORK_DIR/ansi.expected"
assert_files_equal "$WORK_DIR/ansi.expected" "$WORK_DIR/ansi.out" "column counted ANSI escapes as visible table width"

cat > "$WORK_DIR/table.txt" <<'EOF'
name:role:team
Ada:Eng:Kernel
Bob:Ops:Infra
EOF
"${TEST_BIN_DIR}/column" -t -s ':' -o ' | ' "$WORK_DIR/table.txt" > "$WORK_DIR/table.out"
assert_file_contains "$WORK_DIR/table.out" '^name \| role \| team$' "column did not honor the requested separators"

awk 'BEGIN { for (i=0; i<600; ++i) printf "row-%d value-%d\n", i, i }' > "$WORK_DIR/large.txt"
"${TEST_BIN_DIR}/column" -t "$WORK_DIR/large.txt" > "$WORK_DIR/large.out"
[ "$(wc -l < "$WORK_DIR/large.out")" -eq 600 ] || fail "column retained the old fixed row limit"

awk 'BEGIN { for (i = 0; i < 40; ++i) printf "%sfield%d", i ? ":" : "", i; printf "\n"; }' > "$WORK_DIR/wide.txt"
"${TEST_BIN_DIR}/column" -t -s ':' "$WORK_DIR/wide.txt" > "$WORK_DIR/wide.out"
assert_file_contains "$WORK_DIR/wide.out" 'field39' "column retained the old fixed field limit"

column="$TEST_BIN_DIR/column"
printf 'a b\nc d e\n' | "$column" -c 7 > "$WORK_DIR/packed"
printf 'a  b  c\nd  e\n' > "$WORK_DIR/packed.expected"
assert_files_equal "$WORK_DIR/packed.expected" "$WORK_DIR/packed" "default mode did not pack across input rows"
printf 'a b\nc d e\n' | "$column" -xc7 > "$WORK_DIR/down"
printf 'a  c  e\nb  d\n' > "$WORK_DIR/down.expected"
assert_files_equal "$WORK_DIR/down.expected" "$WORK_DIR/down" "column -x should fill down"
printf 'a b\nc\nd e\n' | "$column" -tx > "$WORK_DIR/transpose"
printf 'a  c  d\nb     e\n' > "$WORK_DIR/transpose.expected"
assert_files_equal "$WORK_DIR/transpose.expected" "$WORK_DIR/transpose" "column -tx lost a missing cell"
printf 'a界界b界\n' | "$column" -t -s界 -o: > "$WORK_DIR/fields"
assert_text_equals "$(cat "$WORK_DIR/fields")" 'a::b:' "UTF-8 input separator or empty fields"
printf '::\n' | "$column" -s: -o'|' -c 18446744073709551615 > "$WORK_DIR/empty"
assert_text_equals "$(cat "$WORK_DIR/empty")" '||' "overflow packing zero-width fields"
printf 'a b\n' | "$column" -t -o界 -c4 > "$WORK_DIR/sep"
assert_text_equals "$(cat "$WORK_DIR/sep")" 'a界b' "output separator counted bytes instead of columns"
printf 'a b\n' | "$column" -t -c 3 > "$WORK_DIR/clip"
printf 'a  \n' > "$WORK_DIR/clip.expected"
assert_files_equal "$WORK_DIR/clip.expected" "$WORK_DIR/clip" "cell exceeded exhausted width"
printf '👩‍💻ab\néxy\n' | "$column" -t -c 2 > "$WORK_DIR/graphemes"
printf '👩‍💻\néx\n' > "$WORK_DIR/graphemes.expected"
assert_files_equal "$WORK_DIR/graphemes.expected" "$WORK_DIR/graphemes" "column split a grapheme while clipping"
if printf 'a\000b\n' | "$column" -t > /dev/null 2> "$WORK_DIR/error"; then fail "column accepted a hidden NUL"; fi
