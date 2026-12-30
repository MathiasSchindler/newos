#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir paste_join)

note "phase1 text: paste/join"

printf 'red\nblue\n' > "$WORK_DIR/colors.txt"
printf '1\n2\n' > "$WORK_DIR/numbers.txt"
"${TEST_BIN_DIR}/paste" -d ':' "$WORK_DIR/colors.txt" "$WORK_DIR/numbers.txt" > "$WORK_DIR/paste.out"
printf 'red:1\nblue:2\n' > "$WORK_DIR/paste.expected"
assert_files_equal "$WORK_DIR/paste.expected" "$WORK_DIR/paste.out" "paste did not merge columns with the requested delimiter"

: > "$WORK_DIR/empty"
printf 'a\nb\nc' | "${TEST_BIN_DIR}/paste" -d'§,' "$WORK_DIR/empty" - - "$WORK_DIR/numbers.txt" > "$WORK_DIR/pairs"
printf '§a,b§1\n§c,§2\n' > "$WORK_DIR/pairs.expected"
assert_files_equal "$WORK_DIR/pairs.expected" "$WORK_DIR/pairs" "paste did not share stdin or cycle delimiters across empty columns"
printf 'a\000b\000c\000' | "${TEST_BIN_DIR}/paste" -szd '\0:' "$WORK_DIR/empty" - - > "$WORK_DIR/serial"
printf 'ab:c\000' > "$WORK_DIR/serial.expected"
assert_files_equal "$WORK_DIR/serial.expected" "$WORK_DIR/serial" "paste -s mishandled empty inputs or NUL records"
if "${TEST_BIN_DIR}/paste" -d '' "$WORK_DIR/colors.txt" > /dev/null 2>&1; then fail "paste accepted an empty delimiter list"; fi
if "${TEST_BIN_DIR}/paste" "$WORK_DIR/absent" "$WORK_DIR/colors.txt" > "$WORK_DIR/partial" 2>/dev/null; then fail "paste ignored a missing file"; fi
assert_files_equal "$WORK_DIR/empty" "$WORK_DIR/partial" "paste silently shifted columns on open failure"

printf 'k1 left\nk2 right\n' > "$WORK_DIR/join_left.txt"
printf 'k1 one\nk2 two\n' > "$WORK_DIR/join_right.txt"
"${TEST_BIN_DIR}/join" "$WORK_DIR/join_left.txt" "$WORK_DIR/join_right.txt" > "$WORK_DIR/join.out"
printf 'k1 left one\nk2 right two\n' > "$WORK_DIR/join.expected"
assert_files_equal "$WORK_DIR/join.expected" "$WORK_DIR/join.out" "join did not combine matching sorted keys"

printf 'Äpfel 1\n' > "$WORK_DIR/join_unicode_left.txt"
printf 'äpfel 2\n' > "$WORK_DIR/join_unicode_right.txt"
"${TEST_BIN_DIR}/join" -i "$WORK_DIR/join_unicode_left.txt" "$WORK_DIR/join_unicode_right.txt" > "$WORK_DIR/join_unicode.out"
assert_file_contains "$WORK_DIR/join_unicode.out" '^Äpfel 1 2$' "join -i did not match Unicode keys ignore-case"

printf 'k1:left\nk2:solo\n' > "$WORK_DIR/join_fmt_left.txt"
printf 'k1:right\nk3:extra\n' > "$WORK_DIR/join_fmt_right.txt"
"${TEST_BIN_DIR}/join" -t ':' -o 0,1.2,2.2 -e NONE "$WORK_DIR/join_fmt_left.txt" "$WORK_DIR/join_fmt_right.txt" > "$WORK_DIR/join_fmt.out"
printf 'k1:left:right\n' > "$WORK_DIR/join_fmt.expected"
assert_files_equal "$WORK_DIR/join_fmt.expected" "$WORK_DIR/join_fmt.out" "join -o output selection failed"

printf 'L1:a\n:a\nL3:c\n' > "$WORK_DIR/dup-left"
printf 'a:R1\na:R2\nb:R3\n' > "$WORK_DIR/dup-right"
"${TEST_BIN_DIR}/join" -t: -12 -a1 -a2 -e X -o 0,1.1,2.2 - "$WORK_DIR/dup-right" < "$WORK_DIR/dup-left" > "$WORK_DIR/outer"
printf 'a:L1:R1\na:L1:R2\na:X:R1\na:X:R2\nb:X:R3\nc:L3:X\n' > "$WORK_DIR/outer.expected"
assert_files_equal "$WORK_DIR/outer.expected" "$WORK_DIR/outer" "join lost duplicate pairs or did not replace empty and missing fields"
"${TEST_BIN_DIR}/join" -t: -1 2 -v1 -v2 "$WORK_DIR/dup-left" "$WORK_DIR/dup-right" > "$WORK_DIR/anti"
printf 'b:R3\nc:L3\n' > "$WORK_DIR/anti.expected"
assert_files_equal "$WORK_DIR/anti.expected" "$WORK_DIR/anti" "join -v emitted matched duplicate keys"
printf 'a\0001§\na\0002§L\n' > "$WORK_DIR/binary"
printf 'a\0002§R\n' | "${TEST_BIN_DIR}/join" -t '§' -e X -a1 "$WORK_DIR/binary" - > "$WORK_DIR/binary.out"
printf 'a\0001§X\na\0002§L§R\n' > "$WORK_DIR/binary.expected"
assert_files_equal "$WORK_DIR/binary.expected" "$WORK_DIR/binary.out" "join truncated binary keys or split a UTF-8 delimiter"
if "${TEST_BIN_DIR}/join" "$WORK_DIR/empty" "$WORK_DIR/colors.txt" > /dev/null 2> "$WORK_DIR/order.err"; then fail "join missed a disordered tail"; fi
assert_file_contains "$WORK_DIR/order.err" 'not sorted' "join omitted the order diagnostic"
"${TEST_BIN_DIR}/join" --nocheck-order "$WORK_DIR/empty" "$WORK_DIR/colors.txt" > /dev/null
if "${TEST_BIN_DIR}/join" - - < "$WORK_DIR/empty" 2>/dev/null; then fail "join accepted two stdin operands"; fi
for tool in paste join; do
	if "${TEST_BIN_DIR}/$tool" "$WORK_DIR/numbers.txt" "$WORK_DIR/numbers.txt" < "$WORK_DIR/empty" 1<&0 2> "$WORK_DIR/write.err"; then fail "$tool ignored write failure"; fi
	assert_file_contains "$WORK_DIR/write.err" 'write error' "$tool misreported write failure"
done

printf 'apple\nbanana\ncarrot\n' > "$WORK_DIR/comm_left.txt"
printf 'banana\ncarrot\ndate\n' > "$WORK_DIR/comm_right.txt"
"${TEST_BIN_DIR}/comm" "$WORK_DIR/comm_left.txt" "$WORK_DIR/comm_right.txt" > "$WORK_DIR/comm.out"
printf 'apple\n\t\tbanana\n\t\tcarrot\n\tdate\n' > "$WORK_DIR/comm.expected"
assert_files_equal "$WORK_DIR/comm.expected" "$WORK_DIR/comm.out" "comm did not compare sorted files into three columns"

"${TEST_BIN_DIR}/comm" -12 "$WORK_DIR/comm_left.txt" "$WORK_DIR/comm_right.txt" > "$WORK_DIR/comm_common.out"
printf 'banana\ncarrot\n' > "$WORK_DIR/comm_common.expected"
assert_files_equal "$WORK_DIR/comm_common.expected" "$WORK_DIR/comm_common.out" "comm -12 did not print only common lines"

awk 'BEGIN { for (i = 0; i < 10000; ++i) printf "x"; printf "\n"; }' > "$WORK_DIR/long_left.txt"
cp "$WORK_DIR/long_left.txt" "$WORK_DIR/long_right.txt"
"${TEST_BIN_DIR}/comm" -12 "$WORK_DIR/long_left.txt" "$WORK_DIR/long_right.txt" > "$WORK_DIR/long_comm.out"
[ "$(wc -c < "$WORK_DIR/long_comm.out")" -eq 10001 ] || fail "comm truncated a long streamed record"
"${TEST_BIN_DIR}/paste" "$WORK_DIR/long_left.txt" "$WORK_DIR/long_right.txt" > "$WORK_DIR/long_paste.out"
[ "$(wc -c < "$WORK_DIR/long_paste.out")" -eq 20002 ] || fail "paste truncated a long streamed record"

set --
i=0
while [ "$i" -lt 70 ]; do
	path="$WORK_DIR/paste-$i.txt"
	echo "$i" > "$path"
	set -- "$@" "$path"
	i=$((i + 1))
done
"${TEST_BIN_DIR}/paste" "$@" > "$WORK_DIR/many-paste.out"
[ "$(awk -F '\t' '{ print NF }' "$WORK_DIR/many-paste.out")" -eq 70 ] || fail "paste retained the old fixed file limit"

awk 'BEGIN { for (i = 0; i < 1100; ++i) printf "k%04d left-%d\n", i, i }' > "$WORK_DIR/join_many_left.txt"
awk 'BEGIN { for (i = 0; i < 1100; ++i) printf "k%04d right-%d\n", i, i }' > "$WORK_DIR/join_many_right.txt"
"${TEST_BIN_DIR}/join" "$WORK_DIR/join_many_left.txt" "$WORK_DIR/join_many_right.txt" > "$WORK_DIR/join_many.out"
awk 'BEGIN { for (i = 0; i < 1100; ++i) printf "k%04d left-%d right-%d\n", i, i, i }' > "$WORK_DIR/join_many.expected"
assert_files_equal "$WORK_DIR/join_many.expected" "$WORK_DIR/join_many.out" "join changed or lost rows across read buffers"
