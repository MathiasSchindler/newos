#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir cmp_diff)

note "phase1 text: cmp/diff"

printf 'same\n' > "$WORK_DIR/left.txt"
printf 'same\n' > "$WORK_DIR/right.txt"
printf 'changed\n' > "$WORK_DIR/other.txt"

assert_command_succeeds "${TEST_BIN_DIR}/cmp" -s "$WORK_DIR/left.txt" "$WORK_DIR/right.txt"

if "${TEST_BIN_DIR}/cmp" -s "$WORK_DIR/left.txt" "$WORK_DIR/other.txt"; then
    fail "cmp -s should report a difference for mismatched files"
fi

if "${TEST_BIN_DIR}/diff" -u "$WORK_DIR/left.txt" "$WORK_DIR/other.txt" > "$WORK_DIR/diff.out"; then
    fail "diff -u should have reported a change"
fi

assert_file_contains "$WORK_DIR/diff.out" '^--- ' "diff output was missing the left-file header"
assert_file_contains "$WORK_DIR/diff.out" '^[+][+][+] ' "diff output was missing the right-file header"
assert_file_contains "$WORK_DIR/diff.out" '^@@ ' "diff output was missing the hunk marker"

cmp_list_out=$("${TEST_BIN_DIR}/cmp" -l "$WORK_DIR/left.txt" "$WORK_DIR/other.txt" | tr -d '\r')
printf '%s\n' "$cmp_list_out" > "$WORK_DIR/cmp_l.out"
assert_file_contains "$WORK_DIR/cmp_l.out" '^[0-9][0-9]* ' "cmp -l did not report the differing byte positions"

printf 'A\000\377' > "$WORK_DIR/binary-a"
printf '\377\000A' > "$WORK_DIR/binary-b"
rc=0
"$TEST_BIN_DIR/cmp" -l "$WORK_DIR/binary-a" "$WORK_DIR/binary-b" > "$WORK_DIR/list" || rc=$?
assert_text_equals "$rc" 1 "cmp -l must report differences"
printf '1 101 377\n3 377 101\n' > "$WORK_DIR/list.expected"
assert_files_equal "$WORK_DIR/list.expected" "$WORK_DIR/list" "cmp -l byte values are not octal"
"$TEST_BIN_DIR/cmp" -s -i1 -n1 "$WORK_DIR/binary-a" "$WORK_DIR/binary-b"
{ printf 'sa'; sleep 0.05; printf 'me\n'; } | "$TEST_BIN_DIR/cmp" -s - "$WORK_DIR/left.txt" ||
    fail "cmp mistook a partial pipe read for EOF"
rc=0
"$TEST_BIN_DIR/cmp" -s "$WORK_DIR/missing" "$WORK_DIR/left.txt" 2>/dev/null || rc=$?
assert_text_equals "$rc" 2 "cmp must distinguish unreadable files from differing contents"

awk 'BEGIN { for (i = 0; i < 4096; i++) print "1234567" }' > "$WORK_DIR/block"
{ cat "$WORK_DIR/block"; printf 'ab\nc'; } > "$WORK_DIR/block-a"
{ cat "$WORK_DIR/block"; printf 'ab\nd'; } > "$WORK_DIR/block-b"
rc=0
"$TEST_BIN_DIR/cmp" "$WORK_DIR/block-a" "$WORK_DIR/block-b" > "$WORK_DIR/block.out" || rc=$?
assert_text_equals "$rc" 1 "cmp missed a difference after an equal block"
assert_line_equals "$WORK_DIR/block.out" 'cmp: files differ at byte 32772, line 4098' "cmp lost byte or line position"

if "${TEST_BIN_DIR}/diff" -c "$WORK_DIR/left.txt" "$WORK_DIR/other.txt" > "$WORK_DIR/diff_c.out"; then
    fail "diff -c should have reported a change"
fi
assert_file_contains "$WORK_DIR/diff_c.out" '^\*\*\* ' "diff -c output was missing the left header"
assert_file_contains "$WORK_DIR/diff_c.out" '^--- ' "diff -c output was missing the right header"

if "${TEST_BIN_DIR}/diff" --color=always -u "$WORK_DIR/left.txt" "$WORK_DIR/other.txt" > "$WORK_DIR/diff_color.out"; then
    fail "diff --color=always -u should still report a change"
fi
if ! LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/diff_color.out"; then
    fail "diff --color=always did not emit ANSI color sequences"
fi

if "${TEST_BIN_DIR}/diff" --color=never -u "$WORK_DIR/left.txt" "$WORK_DIR/other.txt" > "$WORK_DIR/diff_plain.out"; then
    fail "diff --color=never -u should still report a change"
fi
if LC_ALL=C grep -q "$(printf '\033')\\[" "$WORK_DIR/diff_plain.out"; then
    fail "diff --color=never unexpectedly emitted ANSI color sequences"
fi

printf 'alpha  beta\n\nGamma\n' > "$WORK_DIR/ws_left.txt"
printf 'alpha beta\ngamma\n' > "$WORK_DIR/ws_right.txt"
if ! "${TEST_BIN_DIR}/diff" -wBi "$WORK_DIR/ws_left.txt" "$WORK_DIR/ws_right.txt" > "$WORK_DIR/diff_ignore.out"; then
    fail "diff -wBi should ignore whitespace, blank-line, and case-only changes"
fi
diff_ignore_text=$(tr -d '\r\n' < "$WORK_DIR/diff_ignore.out")
assert_text_equals "$diff_ignore_text" '' "diff -wBi should not emit output for ignored-only changes"
