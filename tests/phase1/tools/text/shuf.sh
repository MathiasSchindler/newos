#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir shuf)

note "phase1 text: shuf"

cat > "$WORK_DIR/input.txt" <<'EOF'
red
blue
green
EOF

"${TEST_BIN_DIR}/shuf" "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/input.txt" > "$WORK_DIR/input.sorted"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/out.txt" > "$WORK_DIR/out.sorted"
assert_files_equal "$WORK_DIR/input.sorted" "$WORK_DIR/out.sorted" "shuf lost or duplicated lines from the input set"

printf 'red\0blue sky\0green\0' > "$WORK_DIR/zero.in"
printf 'abcdefgh' > "$WORK_DIR/random.bin"
assert_command_succeeds "${TEST_BIN_DIR}/shuf" -z -n 2 --random-source="$WORK_DIR/random.bin" -o "$WORK_DIR/zero.out" "$WORK_DIR/zero.in"
assert_command_succeeds "${TEST_BIN_DIR}/shuf" -z -n 2 --random-source="$WORK_DIR/random.bin" -o "$WORK_DIR/zero_again.out" "$WORK_DIR/zero.in"
assert_files_equal "$WORK_DIR/zero.out" "$WORK_DIR/zero_again.out" "shuf --random-source should be deterministic for the same byte stream"

awk 'BEGIN { for (i=0; i<4200; ++i) printf "item-%d\n", i }' > "$WORK_DIR/large.in"
"${TEST_BIN_DIR}/shuf" --random-source="$WORK_DIR/random.bin" "$WORK_DIR/large.in" > "$WORK_DIR/large.out"
[ "$(wc -l < "$WORK_DIR/large.out")" -eq 4200 ] || fail "shuf retained the old fixed item limit"

awk 'BEGIN { for (i = 0; i < 1500; ++i) printf "x"; printf "\n"; }' > "$WORK_DIR/long.in"
"${TEST_BIN_DIR}/shuf" --random-source="$WORK_DIR/random.bin" "$WORK_DIR/long.in" > "$WORK_DIR/long.out"
[ "$(wc -c < "$WORK_DIR/long.out")" -eq 1501 ] || fail "shuf truncated records at the old fixed line length"

shuf="$TEST_BIN_DIR/shuf"
cd "$WORK_DIR"
printf 'A\000B\n' > bytes
"$shuf" bytes > bytes.out
assert_files_equal bytes bytes.out "shuf truncated an embedded NUL"
printf '\000' > zero.seed
"$shuf" --random-source=zero.seed -i 1-97 -n 2 > sparse
printf '1\n97\n' > sparse.expected
assert_files_equal sparse.expected sparse "sparse sampling repeated a displaced value"
"$shuf" --random-source=zero.seed -i -9223372036854775808-9223372036854775807 -n 3 > bounds
printf '%s\n' -9223372036854775808 9223372036854775807 9223372036854775806 > bounds.expected
assert_files_equal bounds.expected bounds "shuf overflowed at a signed endpoint"
"$shuf" -i 1-1000000000000 -n 50 > small
assert_text_equals "$(sort -u small | wc -l | tr -d ' ')" 50 "large range sample was not distinct"
"$shuf" -e -r --random-source=zero.seed a b c > repeat
printf 'a\na\na\n' > repeat.expected
assert_files_equal repeat.expected repeat "shuf -r should default to the input count"
printf 'stale\n' > old
"$shuf" -n0 -o old input.txt
[ ! -s old ] || fail "shuf -n0 did not truncate output"
cp input.txt inplace
"$shuf" -o inplace inplace
sort inplace > check
assert_files_equal input.sorted check "shuf overwrote its input before reading it"
for invalid in 1-9223372036854775808 -9223372036854775809-0 3-1 '1-0000000000000000000000000000000000000001x'; do
    if "$shuf" -i "$invalid" -n 1 >/dev/null 2>&1; then fail "shuf accepted invalid range"; fi
done
: > empty
rc=0
"$TEST_BIN_DIR/timeout" 3 "$shuf" --random-source=empty input.txt > failed 2> error || rc=$?
assert_text_equals "$rc" 1 "empty random source must fail promptly"
assert_file_contains error 'random source' "missing random-source diagnostic"
