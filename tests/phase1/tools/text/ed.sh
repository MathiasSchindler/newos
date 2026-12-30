#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir ed)

note "phase1 text: ed"

cat > "$WORK_DIR/input.txt" <<'EOF'
one
two
three
EOF

cat > "$WORK_DIR/commands.ed" <<'EOF'
1,$s/two/TWO/g
$a
four
.
1,$n
w
q
EOF

"${TEST_BIN_DIR}/ed" "$WORK_DIR/input.txt" < "$WORK_DIR/commands.ed" > "$WORK_DIR/ed.out"
assert_file_contains "$WORK_DIR/ed.out" '^2[[:space:]]TWO$' "ed substitution or numbered printing failed"
assert_file_contains "$WORK_DIR/ed.out" '^4[[:space:]]four$' "ed append command failed"
cat > "$WORK_DIR/expected.txt" <<'EOF'
one
TWO
three
four
EOF
assert_files_equal "$WORK_DIR/expected.txt" "$WORK_DIR/input.txt" "ed did not write the edited file"

cat > "$WORK_DIR/advanced.txt" <<'EOF'
alpha
beta
alps
foo42
EOF

cat > "$WORK_DIR/read.txt" <<'EOF'
tail
EOF

cat > "$WORK_DIR/advanced.ed" <<EOF
g/^al/s/a/A/
4s/([a-z]+)([0-9]+)/\\2-\\1/
1,~2p
2d
u
\$r $WORK_DIR/read.txt
1,\$n
w
q
EOF

"${TEST_BIN_DIR}/ed" "$WORK_DIR/advanced.txt" < "$WORK_DIR/advanced.ed" > "$WORK_DIR/advanced.out"
assert_file_contains "$WORK_DIR/advanced.out" '^Alpha$' "ed global command or stepped range did not print the first expected line"
assert_file_contains "$WORK_DIR/advanced.out" '^beta$' "ed stepped range did not include the expected boundary line"
assert_file_contains "$WORK_DIR/advanced.out" '^4[[:space:]]42-foo$' "ed regex class/back-reference substitution failed"
assert_file_contains "$WORK_DIR/advanced.out" '^5[[:space:]]tail$' "ed read command did not insert additional file content"
cat > "$WORK_DIR/advanced.expected" <<'EOF'
Alpha
beta
Alps
42-foo
tail
EOF
assert_files_equal "$WORK_DIR/advanced.expected" "$WORK_DIR/advanced.txt" "ed advanced editing commands did not write expected content"

awk 'BEGIN { for (i=0; i<4200; ++i) printf "line-%d\n", i }' > "$WORK_DIR/large.txt"
printf '$p\nq\n' | "${TEST_BIN_DIR}/ed" "$WORK_DIR/large.txt" > "$WORK_DIR/large.out"
assert_file_contains "$WORK_DIR/large.out" '^line-4199$' "ed retained the old fixed document line limit"

awk 'BEGIN { for (i = 0; i < 800; ++i) printf "x"; printf "\n"; }' > "$WORK_DIR/long.txt"
printf '$p\nq\n' | "${TEST_BIN_DIR}/ed" "$WORK_DIR/long.txt" > "$WORK_DIR/long.out"
[ "$(wc -c < "$WORK_DIR/long.out")" -eq 801 ] || fail "ed truncated a long document line"

ed="$TEST_BIN_DIR/ed"
cd "$WORK_DIR"
printf '0a\nzero\n.\n1p\n+2p\n.-1p\n2,3w part\nu\n%%p\nq\n' | "$ed" -s input.txt > range.out
printf 'one\nTWO\n' > part.expected
assert_files_equal part.expected part "ed ignored the write range"
printf 'zero\nTWO\none\none\nTWO\nthree\nfour\n' > range.expected
assert_files_equal range.expected range.out "ed relative addresses, zero append, undo or % range"

printf 'one\ntwo\nthree\nfour\n' > source
printf 'g/^t/d\ng/^o/p\nu\n%%p\nu\n%%p\nQ\n' | "$ed" source > global.out
printf 'one\none\ntwo\nthree\nfour\none\nfour\n' > global.expected
assert_files_equal global.expected global.out "global printing clobbered undo or global delete skipped a line"
printf '1,$s/$/!/g\n1s/^/start-/g\n1p\nQ\n' | "$ed" source > anchor.out
assert_file_contains anchor.out '^start-one!$' "zero-width replacement duplicated input"
printf '1s/one/first\\nlast/\n.p\nQ\n' | "$ed" source > multi.out
assert_text_equals "$(cat multi.out)" last "current address after multiline substitution"
printf 'a\n%070000d\n.\ns/0/ab/g\nw expanded\nq\n' 0 | "$ed" -s
assert_text_equals "$(wc -c < expanded | tr -d ' ')" 140001 "ed long insert or growing substitution"
printf '1d\nq\nw saved\nq\n' | "$ed" -s source > quit.out 2> quit.err
assert_file_contains quit.err '^?$' "ed did not warn about unsaved edits"
printf 'two\nthree\nfour\n' > saved.expected
assert_files_equal saved.expected saved "first q discarded unsaved edits"
printf '1d\nq\nq\n' | "$ed" source > quit.out 2> quit.err
assert_text_equals "$(cat quit.err)" '?' "a second q should confirm discard"
printf '1d\nQ\n' | "$ed" source > quit.out 2> quit.err
[ ! -s quit.err ] || fail "Q should discard without warning"
if printf '1d\ns/[/x/\nu\n%%p\nq\n' | "$ed" source > bad.out 2> bad.err; then
    fail "ed ignored a malformed regex"
fi
assert_files_equal source bad.out "failed substitution destroyed previous undo"
if printf '18446744073709551617d\n%%p\nQ\n' | "$ed" source > bad.out 2> bad.err; then
    fail "ed wrapped an oversized address"
fi
assert_files_equal source bad.out "invalid address changed the document"
if printf '1c\nunfinished\n' | "$ed" source > bad.out 2> bad.err; then fail "ed accepted incomplete change"; fi
printf 'a\000b\n' > binary
if "$ed" binary </dev/null > bad.out 2> bad.err; then fail "ed silently truncated binary input"; fi
