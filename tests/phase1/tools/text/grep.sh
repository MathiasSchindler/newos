#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir grep)

note "phase1 text: grep"

cat > "$WORK_DIR/input.txt" <<'EOF'
alpha
skip
alpha beta
EOF

"${TEST_BIN_DIR}/grep" -n 'alpha' "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"
printf '1:alpha\n3:alpha beta\n' > "$WORK_DIR/numbered.expected"
assert_files_equal "$WORK_DIR/numbered.expected" "$WORK_DIR/out.txt" "grep -n returned incorrect numbered matches"

"${TEST_BIN_DIR}/grep" -v 'skip' "$WORK_DIR/input.txt" > "$WORK_DIR/invert.out"
printf 'alpha\nalpha beta\n' > "$WORK_DIR/invert.expected"
assert_files_equal "$WORK_DIR/invert.expected" "$WORK_DIR/invert.out" "grep -v did not filter the excluded line"

mkdir -p "$WORK_DIR/tree/nested"
printf 'Hello\nworld\nHELLO\n' > "$WORK_DIR/tree/a.txt"
printf 'hello nested\nskip me\n' > "$WORK_DIR/tree/nested/b.txt"
"${TEST_BIN_DIR}/grep" -ir hello "$WORK_DIR/tree" > "$WORK_DIR/recursive.out"
assert_file_contains "$WORK_DIR/recursive.out" 'a.txt:Hello' "grep -ir missed the top-level match"
assert_file_contains "$WORK_DIR/recursive.out" 'b.txt:hello nested' "grep -ir missed the nested match"

printf 'Äpfel\nÖl\n' > "$WORK_DIR/unicode.txt"
"${TEST_BIN_DIR}/grep" -i -F 'äpfel' "$WORK_DIR/unicode.txt" > "$WORK_DIR/unicode_fixed.out"
assert_line_equals "$WORK_DIR/unicode_fixed.out" 'Äpfel' "grep -i -F did not match Unicode text"
"${TEST_BIN_DIR}/grep" -iw 'öl' "$WORK_DIR/unicode.txt" > "$WORK_DIR/unicode_word.out"
assert_line_equals "$WORK_DIR/unicode_word.out" 'Öl' "grep -iw did not match a Unicode whole word"

printf 'مرحبا،عالم\ncafé noir\ncan\047t stop\n' > "$WORK_DIR/unicode_boundaries.txt"
"${TEST_BIN_DIR}/grep" -w 'مرحبا' "$WORK_DIR/unicode_boundaries.txt" > "$WORK_DIR/arabic_word.out"
assert_line_equals "$WORK_DIR/arabic_word.out" 'مرحبا،عالم' "grep -w did not recognize Unicode punctuation as a word boundary"
if "${TEST_BIN_DIR}/grep" -w 'cafe' "$WORK_DIR/unicode_boundaries.txt" > /dev/null; then
    fail "grep -w split a base letter from its combining mark"
fi
if "${TEST_BIN_DIR}/grep" -w 'can' "$WORK_DIR/unicode_boundaries.txt" > /dev/null; then
    fail "grep -w split a word at an internal apostrophe"
fi

printf 'cat\nscatter\ncat_\n' > "$WORK_DIR/ascii_word.txt"
"${TEST_BIN_DIR}/grep" -Fw 'cat' "$WORK_DIR/ascii_word.txt" > "$WORK_DIR/ascii_word.out"
printf 'cat\n' > "$WORK_DIR/ascii_word.expected"
assert_files_equal "$WORK_DIR/ascii_word.expected" "$WORK_DIR/ascii_word.out" "grep -Fw did not respect ASCII word boundaries"

printf 'Hello\nNope\nHello\n' > "$WORK_DIR/count.txt"
grep_count=$("${TEST_BIN_DIR}/grep" -c Hello "$WORK_DIR/count.txt")
assert_text_equals "$grep_count" '2' "grep -c reported the wrong match count"
assert_command_succeeds "${TEST_BIN_DIR}/grep" -q Hello "$WORK_DIR/count.txt"

printf 'X("src/shared/runtime/memory.c")\nX("src/shared/tool_io.c")\nX("src/shared/archive_util.c")\nX("src/shared/math/bignum.c")\nX("src/shared/xml/xml.c")\n' > "$WORK_DIR/manifest.txt"
"${TEST_BIN_DIR}/grep" -oE '"src/shared/(runtime/[^"]+|math/[^"]+|xml/[^"]+|tool_[^"]+|archive_util)\.c"' "$WORK_DIR/manifest.txt" > "$WORK_DIR/manifest.out"
printf '"src/shared/%s"\n' runtime/memory.c tool_io.c archive_util.c math/bignum.c xml/xml.c > "$WORK_DIR/manifest.expected"
assert_files_equal "$WORK_DIR/manifest.expected" "$WORK_DIR/manifest.out" "grep -oE did not extract the exact manifest entries"

printf 'abc123\nplain\n' > "$WORK_DIR/posix-ere.txt"
"${TEST_BIN_DIR}/grep" -E '^[[:alpha:]]+[[:digit:]]+$' "$WORK_DIR/posix-ere.txt" > "$WORK_DIR/posix-ere.out"
assert_line_equals "$WORK_DIR/posix-ere.out" 'abc123' "grep -E did not support POSIX named classes"
if "${TEST_BIN_DIR}/grep" '^abc(123)$' "$WORK_DIR/posix-ere.txt" > "$WORK_DIR/bre-literal.out"; then
    fail "basic grep treated unescaped parentheses as a capture group"
fi
"${TEST_BIN_DIR}/grep" '^abc\(123\)$' "$WORK_DIR/posix-ere.txt" > "$WORK_DIR/bre-group.out"
assert_line_equals "$WORK_DIR/bre-group.out" 'abc123' "basic grep did not support escaped capture groups"

printf '%07000dMARKER\n' 0 > "$WORK_DIR/long.txt"
"${TEST_BIN_DIR}/grep" 'MARKER' "$WORK_DIR/long.txt" > "$WORK_DIR/long.out"
assert_files_equal "$WORK_DIR/long.txt" "$WORK_DIR/long.out" "grep failed to return the complete long matching line"

"${TEST_BIN_DIR}/grep" --color=always 'alpha' "$WORK_DIR/input.txt" > "$WORK_DIR/color.out"
if ! LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/color.out"; then
    fail "grep --color=always did not emit ANSI color sequences"
fi

"${TEST_BIN_DIR}/grep" --color=never 'alpha' "$WORK_DIR/input.txt" > "$WORK_DIR/plain.out"
if LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/plain.out"; then
    fail "grep --color=never unexpectedly emitted ANSI color sequences"
fi

grep_bin="$TEST_BIN_DIR/grep"
printf '%065533d\nxxneedle\nend\n' 0 > "$WORK_DIR/sparse"
printf 'xxneedle\n' > "$WORK_DIR/sparse.expected"
"$grep_bin" -F -e needle -e other -e third "$WORK_DIR/sparse" > "$WORK_DIR/sparse.out"
assert_files_equal "$WORK_DIR/sparse.expected" "$WORK_DIR/sparse.out" "grep discarded a partial line after a long run of misses"
printf '%01024d\nbad\000text\nneedle\n' 0 > "$WORK_DIR/sparse"
status=0
"$grep_bin" -F -e needle -e other "$WORK_DIR/sparse" > /dev/null 2> "$WORK_DIR/error" || status=$?
assert_text_equals "$status" 2 "grep skipped a NUL in an otherwise nonmatching block"
printf '%0131072dTAIL\nmiss\nTAIL' 0 > "$WORK_DIR/oversize.txt"
printf '%0131072dTAIL\nTAIL\n' 0 > "$WORK_DIR/oversize.expected"
"$grep_bin" TAIL "$WORK_DIR/oversize.txt" > "$WORK_DIR/oversize.out"
assert_files_equal "$WORK_DIR/oversize.expected" "$WORK_DIR/oversize.out" "grep lost text across multiple input buffers"
"$grep_bin" -Fnoc TAIL "$WORK_DIR/oversize.txt" > "$WORK_DIR/long-count.out"
assert_line_equals "$WORK_DIR/long-count.out" '2' "grep -c missed long or unterminated lines"
printf '%065534dneedle needle\nother\nneedle%0131072dneedle\nneedle' 0 0 |
    "$grep_bin" -Fc -e needle -e other > "$WORK_DIR/split-count"
assert_line_equals "$WORK_DIR/split-count" 4 "grep -Fc double counted or dropped a split record"
printf '%065532dabcdefghijklmnop\naxxxxxxxxxxxxxxp\nabcdefghijklmnopabcdefghijklmnop' 0 |
    "$grep_bin" -Fc abcdefghijklmnop > "$WORK_DIR/endpoints"
assert_line_equals "$WORK_DIR/endpoints" 2 "grep -Fc lost a split match or accepted matching endpoints alone"
printf 'axxaaxxaaxxaaxxaaxxaabba\n' | "$grep_bin" -Fo abba > "$WORK_DIR/retry-short"
assert_line_equals "$WORK_DIR/retry-short" abba "grep skipped a short match after false candidates"
status=0
printf 'needle\nneedle\000bad\n' | "$grep_bin" -Fc needle > /dev/null 2> "$WORK_DIR/error" || status=$?
assert_text_equals "$status" 2 "grep -Fc ignored NUL after a match"
printf 'beta\nxxalpha23\nab\nb\n' | "$grep_bin" -Eo 'alpha[0-9]+|beta|a?b$' > "$WORK_DIR/optional"
printf 'beta\nalpha23\nab\nb\n' > "$WORK_DIR/optional.expected"
assert_files_equal "$WORK_DIR/optional.expected" "$WORK_DIR/optional" "grep skipped an alternative or optional start"
"$grep_bin" -Eo '^.*TAIL$' "$WORK_DIR/oversize.txt" > "$WORK_DIR/long-fragments.out"
assert_files_equal "$WORK_DIR/oversize.expected" "$WORK_DIR/long-fragments.out" "grep -o truncated a long match"

printf 'abc ab\nno\ncabc\n' > "$WORK_DIR/patterns.txt"
"$grep_bin" -noe a -e abc -eab "$WORK_DIR/patterns.txt" > "$WORK_DIR/patterns.out"
printf '1:abc\n1:ab\n3:abc\n' > "$WORK_DIR/patterns.expected"
assert_files_equal "$WORK_DIR/patterns.expected" "$WORK_DIR/patterns.out" "grep -e did not select leftmost longest fragments"
printf 'ushers his she ahishers\nabcde\n' | "$grep_bin" -Fo -e he -e she -e hers -e his -e abcd -e b -e abcde > "$WORK_DIR/trie"
printf 'she\nhis\nshe\nhis\nhers\nabcde\n' > "$WORK_DIR/trie.expected"
assert_files_equal "$WORK_DIR/trie.expected" "$WORK_DIR/trie" "grep lost a suffix, overlap or later longer match"
printf 'xabcy ab xy\n' | "$grep_bin" -Fwo -e abc -e xy -e ab > "$WORK_DIR/words"
printf 'ab\nxy\n' > "$WORK_DIR/words.expected"
assert_files_equal "$WORK_DIR/words.expected" "$WORK_DIR/words" "grep -Fw bypassed word boundaries"
printf '%065534dneedle\nno\n' 0 | "$grep_bin" -Fo -e needle -e needless > "$WORK_DIR/edge"
assert_text_equals "$(cat "$WORK_DIR/edge")" needle "grep missed a literal crossing the 64 KiB boundary"
"$grep_bin" -Fq -e needle -e other -e third "$WORK_DIR/edge" || fail "grep root filter missed its first candidate"
printf '%065534dneedle' 0 | "$grep_bin" -Fq needle || fail "grep -Fq lost a split, unterminated match"
status=0
printf 'needle\000bad\n' | "$grep_bin" -Fq needle 2>"$WORK_DIR/error" || status=$?
assert_text_equals "$status" 2 "grep -Fq accepted a NUL on the matching line"
printf 'needle\n\000bad\n' | "$grep_bin" -Fq needle || fail "grep -Fq scanned past a complete matching line"
printf 'other ab\nab\nabacus\n' | "$grep_bin" -n '^ab$' > "$WORK_DIR/anchored"
assert_text_equals "$(cat "$WORK_DIR/anchored")" '2:ab' "grep treated an exact literal as a substring"
printf 'xabc1\nabc2\nac3\nabcx\n' | "$grep_bin" -En '^[a]b?c[0-9]+' > "$WORK_DIR/anchored"
printf '2:abc2\n3:ac3\n' > "$WORK_DIR/anchored.expected"
assert_files_equal "$WORK_DIR/anchored.expected" "$WORK_DIR/anchored" "grep skipped an optional atom after an anchored prefix"
printf 'aaaaaaaab\n' | "$grep_bin" -Fo aaaab > "$WORK_DIR/retry"
assert_text_equals "$(cat "$WORK_DIR/retry")" aaaab "grep skipped an overlapping literal after frequent starts"
printf 'abc\nsecond\n' | "$grep_bin" -Fo -e ab -e abc -e second > "$WORK_DIR/alternatives"
printf 'abc\nsecond\n' > "$WORK_DIR/alternatives.expected"
assert_files_equal "$WORK_DIR/alternatives.expected" "$WORK_DIR/alternatives" "grep literal shortcut broke longest output"
"$grep_bin" -Eon '(a|ab|abc)' "$WORK_DIR/patterns.txt" > "$WORK_DIR/alternatives.out"
assert_files_equal "$WORK_DIR/patterns.expected" "$WORK_DIR/alternatives.out" "grep -E preferred the first alternative over the longest"
"$grep_bin" -on '^' "$WORK_DIR/patterns.txt" > "$WORK_DIR/zero.out"
[ ! -s "$WORK_DIR/zero.out" ] || fail "grep -o printed empty matches or prefixes"
printf 'baac\n' | "$grep_bin" -o 'a*' > "$WORK_DIR/zero.out"
printf 'aa\n' > "$WORK_DIR/zero.expected"
assert_files_equal "$WORK_DIR/zero.expected" "$WORK_DIR/zero.out" "grep -o lost a nonempty match after an empty match"
printf 'abc\n' | "$grep_bin" -l abc > "$WORK_DIR/stdin.out"
assert_line_equals "$WORK_DIR/stdin.out" '(standard input)' "grep -l did not label stdin"

printf '1\n2\n3\n4\nhit\n6\nhit\n8\n9\n10\n11\nhit\n' | "$grep_bin" -nC1 hit > "$WORK_DIR/context.out"
printf '4-4\n5:hit\n6-6\n7:hit\n8-8\n--\n11-11\n12:hit\n' > "$WORK_DIR/context.expected"
assert_files_equal "$WORK_DIR/context.expected" "$WORK_DIR/context.out" "grep context groups overlapped or lost separators"
awk 'BEGIN { for (i=1; i<=84; ++i) print i; print "hit" }' > "$WORK_DIR/backlog"
"$grep_bin" -B80 hit "$WORK_DIR/backlog" > "$WORK_DIR/backlog.out"
tail -n 81 "$WORK_DIR/backlog" > "$WORK_DIR/backlog.expected"
assert_files_equal "$WORK_DIR/backlog.expected" "$WORK_DIR/backlog.out" "grep -B truncated or misordered ring entries"

printf '%s:2\n%s:0\n' "$WORK_DIR/input.txt" "$WORK_DIR/count.txt" > "$WORK_DIR/count.expected"
for workers in 1 4; do
    NEWOS_GREP_WORKERS=$workers "$grep_bin" -c alpha "$WORK_DIR/input.txt" "$WORK_DIR/count.txt" > "$WORK_DIR/count.out"
    assert_files_equal "$WORK_DIR/count.expected" "$WORK_DIR/count.out" "grep -c changed file order or omitted zero counts"
    status=0
    NEWOS_GREP_WORKERS=$workers "$grep_bin" -c alpha "$WORK_DIR/input.txt" "$WORK_DIR/missing" \
        > "$WORK_DIR/partial.out" 2> "$WORK_DIR/partial.err" || status=$?
    assert_text_equals "$status" 2 "grep must distinguish file errors from no matches"
    assert_line_equals "$WORK_DIR/partial.err" "grep: cannot open $WORK_DIR/missing" "grep should report only the open error"
done
"$grep_bin" -q alpha "$WORK_DIR/input.txt" "$WORK_DIR/missing" 2> "$WORK_DIR/quiet.err"
[ ! -s "$WORK_DIR/quiet.err" ] || fail "grep -q opened a later file after finding a match"
status=0
"$grep_bin" -q absent "$WORK_DIR/input.txt" || status=$?
assert_text_equals "$status" 1 "grep should return 1 for no match"
for invalid in '[' '(' 'a{3,2}' '[z-a]' '[[:bad:]]'; do
    status=0
    "$grep_bin" -E "$invalid" < /dev/null 2> "$WORK_DIR/regex.err" || status=$?
    assert_text_equals "$status" 2 "grep should reject invalid regex before reading input"
    assert_line_equals "$WORK_DIR/regex.err" "grep: invalid regular expression: $invalid" "missing grep regex diagnostic"
done
status=0
"$grep_bin" alpha < "$WORK_DIR/input.txt" 1<&0 2> "$WORK_DIR/write.err" || status=$?
assert_text_equals "$status" 2 "grep should return 2 on output failure"
assert_line_equals "$WORK_DIR/write.err" 'grep: write error' "grep mislabeled an output failure"

printf 'abc\nabcd\n' | "$grep_bin" -Eo '(a(b|bc)|ab)d' > "$WORK_DIR/nested.out"
printf 'abcd\n' > "$WORK_DIR/nested.expected"
assert_files_equal "$WORK_DIR/nested.expected" "$WORK_DIR/nested.out" "grep lost the enclosing expression after a nested group"
printf 'foo foo\nmiss\n' | "$grep_bin" -Fn -e 'foo
other' > "$WORK_DIR/newline.out"
assert_line_equals "$WORK_DIR/newline.out" '1:foo foo' "grep did not separate newline-delimited patterns"

mkdir "$WORK_DIR/many"
i=0
while [ "$i" -lt 70 ]; do
    printf 'match\n' > "$WORK_DIR/many/$i"
    i=$((i + 1))
done
"$grep_bin" -rl match "$WORK_DIR/many" > "$WORK_DIR/many.out"
[ "$(wc -l < "$WORK_DIR/many.out")" -eq 70 ] || fail "recursive grep lost entries while growing its directory list"
